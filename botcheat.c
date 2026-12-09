// botcheat.c - StandChillow (offline, iOS) ESP + silent-aim enabler
// Uses the game's own built-in cheat parameter objects.
// Build: zig build-lib botcheat.c -dynamic -target aarch64-ios.15.0 -O ReleaseFast -fPIC -lc -femit-bin=botcheat.dylib
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <unistd.h>
#include <stdlib.h>
#include <mach-o/dyld.h>

typedef void *(*fn_g)(void);
typedef void *(*fn_gp)(void *);
typedef const void **(*fn_asms)(void *, size_t *);
typedef void *(*fn_cfn)(void *, const char *, const char *);
typedef void *(*fn_fld)(void *, const char *);
typedef void (*fn_fget)(void *, void *, void *);
typedef void (*fn_fset)(void *, void *, void *);
typedef void (*fn_fsget)(void *, void *);
typedef void (*fn_fsset)(void *, void *);
typedef void *(*fn_meth)(void *, const char *, int);

static fn_g p_domain_get; static fn_gp p_thread_attach; static fn_asms p_domain_get_assemblies;
static fn_gp p_assembly_get_image; static fn_cfn p_class_from_name; static fn_fld p_class_get_field_from_name;
static fn_fget p_field_get_value; static fn_fset p_field_set_value;
static fn_fsget p_field_static_get_value; static fn_fsset p_field_static_set_value;

static FILE *g_log;
static void L(const char *fmt, ...) {
    if (!g_log) return;
    va_list ap; va_start(ap, fmt); vfprintf(g_log, fmt, ap); va_end(ap);
    fputc('\n', g_log); fflush(g_log);
}

static int opt_esp = 1, opt_aim = 1, opt_silent = 1, opt_ammo = 1, opt_fovdraw = 1;
static float opt_fov = 45.0f;

static void load_cfg(void) {
    const char *home = getenv("HOME");
    char p[512];
    if (!home) return;
    snprintf(p, sizeof(p), "%s/Documents/botcheat.cfg", home);
    FILE *f = fopen(p, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char k[64]; float v = 0;
        if (sscanf(line, "%63[^=]=%f", k, &v) == 2) {
            if (!strcmp(k, "esp")) opt_esp = v != 0;
            else if (!strcmp(k, "aim")) opt_aim = v != 0;
            else if (!strcmp(k, "silent")) opt_silent = v != 0;
            else if (!strcmp(k, "ammo")) opt_ammo = v != 0;
            else if (!strcmp(k, "fov")) opt_fov = v;
            else if (!strcmp(k, "drawfov")) opt_fovdraw = v != 0;
        }
    }
    fclose(f);
    L("[botcheat] cfg esp=%d aim=%d silent=%d ammo=%d fov=%.1f", opt_esp, opt_aim, opt_silent, opt_ammo, opt_fov);
}

static char *find_unity_path(void) {
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (nm && strstr(nm, "UnityFramework")) return (char *)nm;
    }
    return NULL;
}

static int resolve_api(void) {
    void *h = RTLD_DEFAULT;
    p_domain_get = (fn_g)dlsym(h, "il2cpp_domain_get");
    if (!p_domain_get) {
        char *path = find_unity_path();
        if (path) h = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
        p_domain_get = (fn_g)dlsym(h, "il2cpp_domain_get");
    }
    if (!p_domain_get) return 0;
    p_thread_attach = (fn_gp)dlsym(h, "il2cpp_thread_attach");
    p_domain_get_assemblies = (fn_asms)dlsym(h, "il2cpp_domain_get_assemblies");
    p_assembly_get_image = (fn_gp)dlsym(h, "il2cpp_assembly_get_image");
    p_class_from_name = (fn_cfn)dlsym(h, "il2cpp_class_from_name");
    p_class_get_field_from_name = (fn_fld)dlsym(h, "il2cpp_class_get_field_from_name");
    p_field_get_value = (fn_fget)dlsym(h, "il2cpp_field_get_value");
    p_field_set_value = (fn_fset)dlsym(h, "il2cpp_field_set_value");
    p_field_static_get_value = (fn_fsget)dlsym(h, "il2cpp_field_static_get_value");
    p_field_static_set_value = (fn_fsset)dlsym(h, "il2cpp_field_static_set_value");
    return p_class_from_name && p_field_get_value && p_field_set_value && p_class_get_field_from_name;
}

static void *image_byname(void *domain, const char *want) {
    size_t cnt = 0;
    const void **asms = p_domain_get_assemblies(domain, &cnt);
    for (size_t i = 0; asms && i < cnt; i++) {
        void *img = p_assembly_get_image(asms[i]);
        if (!img) continue;
        const char *nm = *(const char **)img;
        if (nm && strstr(nm, want)) return img;
    }
    return NULL;
}

static void sb(void *o, void *f, uint8_t v) { if (o && f) p_field_set_value(o, f, &v); }
static void si(void *o, void *f, int32_t v) { if (o && f) p_field_set_value(o, f, &v); }
static void sf(void *o, void *f, float v) { if (o && f) p_field_set_value(o, f, &v); }

typedef struct {
    void *kParams, *kAim, *kWeap, *kGame;
    void *f_cmpi, *f_cmri, *f_defParams, *f_svc;
    void *f_cheatsEnabled;
    void *f_aimEsp, *f_weapon, *f_player;
    void *f_aim_en, *f_box, *f_skel, *f_line, *f_linetop;
    void *f_aimbot, *f_silent, *f_fov, *f_drawfov, *f_thick;
    void *f_infAmmo, *f_infNade;
    void *f_svc_params, *f_svc_params2;
} ctx;

static int init_ctx(void *img, ctx *c) {
    memset(c, 0, sizeof(*c));
    const char *NS_GAME = "Chillow.StandChillow.Game";
    const char *NS_CHT  = "Chillow.StandChillow.Game.Cheats";
    c->kGame   = p_class_from_name(img, NS_GAME, "GameController");
    void *kMatch = p_class_from_name(img, NS_GAME, "GameMatchSettings");
    c->kParams = p_class_from_name(img, NS_CHT, "CheatParameters");
    c->kAim    = p_class_from_name(img, NS_CHT, "AimEspCheatParameters");
    c->kWeap   = p_class_from_name(img, NS_CHT, "WeaponCheatParameters");
    if (!c->kGame || !c->kParams || !c->kAim || !c->kWeap) {
        L("[botcheat] miss class game=%p params=%p aim=%p weap=%p", c->kGame, c->kParams, c->kAim, c->kWeap);
        return 0;
    }
    c->f_cmpi = p_class_get_field_from_name(c->kGame, "<cmpi>k__BackingField");
    c->f_cmri = p_class_get_field_from_name(c->kGame, "cmri");
    c->f_defParams = p_class_get_field_from_name(c->kGame, "_defaultCheatParameters");
    c->f_svc = p_class_get_field_from_name(c->kGame, "cmrg");
    if (kMatch) c->f_cheatsEnabled = p_class_get_field_from_name(kMatch, "_cheatsEnabled");
    c->f_aimEsp = p_class_get_field_from_name(c->kParams, "_aimEsp");
    c->f_weapon = p_class_get_field_from_name(c->kParams, "_weapon");
    c->f_player = p_class_get_field_from_name(c->kParams, "_player");
    c->f_aim_en = p_class_get_field_from_name(c->kAim, "_enabled");
    c->f_box = p_class_get_field_from_name(c->kAim, "_drawBoxes");
    c->f_skel = p_class_get_field_from_name(c->kAim, "_drawSkeleton");
    c->f_line = p_class_get_field_from_name(c->kAim, "_drawSnapline");
    c->f_linetop = p_class_get_field_from_name(c->kAim, "_drawSnaplineFromTop");
    c->f_aimbot = p_class_get_field_from_name(c->kAim, "_aimbotEnabled");
    c->f_silent = p_class_get_field_from_name(c->kAim, "_aimbotUseSilentAim");
    c->f_fov = p_class_get_field_from_name(c->kAim, "_silentAimFov");
    c->f_drawfov = p_class_get_field_from_name(c->kAim, "_silentAimDrawFov");
    c->f_thick = p_class_get_field_from_name(c->kAim, "_drawThickness");
    c->f_infAmmo = p_class_get_field_from_name(c->kWeap, "_infinityAmmo");
    c->f_infNade = p_class_get_field_from_name(c->kWeap, "_infinityGrenades");
    void *kSvc = p_class_from_name(img, "", "cva");
    if (kSvc) {
        c->f_svc_params = p_class_get_field_from_name(kSvc, "<cotb>k__BackingField");
        c->f_svc_params2 = p_class_get_field_from_name(kSvc, "cotg");
    }
    L("[botcheat] fields aimEsp=%p aimbot=%p fov=%p cmpif=%p defParams=%p svc=%p", c->f_aimEsp,
      c->f_aimbot, c->f_fov, c->f_cmpi, c->f_defParams, c->f_svc);
    return c->f_aimEsp && c->f_aimbot && c->f_cmpi;
}

static void apply_params(ctx *c, void *params) {
    if (!params) return;
    void *aim = NULL, *weap = NULL;
    if (c->f_aimEsp) p_field_get_value(params, c->f_aimEsp, &aim);
    if (c->f_weapon) p_field_get_value(params, c->f_weapon, &weap);
    if (aim) {
        sb(aim, c->f_aim_en, opt_esp || opt_aim);
        if (opt_esp) {
            sb(aim, c->f_box, 1); sb(aim, c->f_skel, 1);
            sb(aim, c->f_line, 1); sb(aim, c->f_linetop, 1);
            sf(aim, c->f_thick, 1.2f);
        }
        sb(aim, c->f_aimbot, opt_aim);
        sb(aim, c->f_silent, opt_silent);
        sf(aim, c->f_fov, opt_fov);
        sb(aim, c->f_drawfov, opt_fovdraw);
    }
    if (weap && opt_ammo) {
        sb(weap, c->f_infAmmo, 1);
        sb(weap, c->f_infNade, 1);
    }
}

static void tick(ctx *c) {
    void *gc = NULL;
    if (p_field_static_get_value && c->f_cmpi) p_field_static_get_value(c->f_cmpi, &gc);
    else if (c->f_cmpi) p_field_get_value(NULL, c->f_cmpi, &gc);
    if (!gc) return;
    void *settings = NULL;
    if (c->f_cmri) p_field_get_value(gc, c->f_cmri, &settings);
    if (settings && c->f_cheatsEnabled) sb(settings, c->f_cheatsEnabled, 1);
    void *p1 = NULL;
    if (c->f_defParams) p_field_get_value(gc, c->f_defParams, &p1);
    void *svc = NULL;
    if (c->f_svc) p_field_get_value(gc, c->f_svc, &svc);
    void *p2 = NULL, *p3 = NULL;
    if (svc && c->f_svc_params) p_field_get_value(svc, c->f_svc_params, &p2);
    if (svc && c->f_svc_params2) p_field_get_value(svc, c->f_svc_params2, &p3);
    apply_params(c, p1);
    apply_params(c, p2);
    apply_params(c, p3);
}

static void *worker(void *arg) {
    (void)arg;
    const char *home = getenv("HOME");
    char p[512];
    snprintf(p, sizeof(p), "%s/Documents/botcheat.log", home ? home : "/tmp");
    g_log = fopen(p, "a");
    L("---- [botcheat] dylib loaded ----");
    load_cfg();
    while (!resolve_api()) usleep(500000);
    L("[botcheat] api ok");
    void *domain = NULL;
    while (!(domain = p_domain_get())) usleep(500000);
    if (p_thread_attach) p_thread_attach(domain);
    L("[botcheat] domain=%p", domain);
    void *img = NULL;
    while (!(img = image_byname(domain, "StandChillow.Client"))) usleep(1000000);
    L("[botcheat] image=%p", img);
    ctx c;
    while (!init_ctx(img, &c)) usleep(1000000);
    int seen = 0;
    for (;;) {
        void *gc = NULL;
        if (p_field_static_get_value) p_field_static_get_value(c.f_cmpi, &gc);
        else p_field_get_value(NULL, c.f_cmpi, &gc);
        if (gc && !seen) { L("[botcheat] GameController=%p applied", gc); seen = 1; }
        tick(&c);
        sleep(1);
    }
    return NULL;
}

__attribute__((constructor)) static void start(void) {
    pthread_t t;
    if (pthread_create(&t, NULL, worker, NULL) == 0) pthread_detach(t);
}
