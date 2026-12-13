// 2K WipeFX v0.1 (discovery build)
// Hooks the game's broadcast wipe / replay / highlight functions, logs when each one runs and for how long,
// and has two experimental switches (skip, redirect). Everything is OFF unless wipefx.cfg says otherwise.
// Loads without any classes.dex edit: add a DT_NEEDED on the game lib (tools/inject-needed.sh), the constructor does the rest.
#include <dlfcn.h>
#include <link.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <ctype.h>
#include <time.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif
#include "And64InlineHook.hpp"

#define VERSION "0.1.1"

// ---------------------------------------------------------------- time, paths, log
static double now_sec() { timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec + ts.tv_nsec * 1e-9; }
static double t0() { static double v = now_sec(); return v; }   // start of the log clock (lazy: constructor order is not guaranteed)

static char g_pkg[160]  = "com.t2ksports.nba2k20and";
static char g_dir0[300] = "/storage/emulated/0/Android/data/com.t2ksports.nba2k20and/files/";
static char g_dir1[300] = "/data/data/com.t2ksports.nba2k20and/files/";
static char g_dir2[64] = "/storage/emulated/0/AngkolFX/";           // easy-to-find third place (same folder DisplayFX uses)
static bool g_mainProc = true;
static const char *dir_of(int k) { return k == 0 ? g_dir0 : (k == 1 ? g_dir1 : g_dir2); }

static void init_paths() {
  t0();                       // package name from /proc/self/cmdline, so any repackaged APK keeps its own folder
  char cmd[160] = {};
  int fd = open("/proc/self/cmdline", O_RDONLY);
  if (fd >= 0) { ssize_t n = read(fd, cmd, sizeof cmd - 1); close(fd); if (n > 0) cmd[n] = 0; else cmd[0] = 0; }
  if (strchr(cmd, ':')) { g_mainProc = false; *strchr(cmd, ':') = 0; }
  bool ok = cmd[0] && strchr(cmd, '.');
  for (const char *p = cmd; *p && ok; p++) if (!(isalnum((unsigned char)*p) || *p == '.' || *p == '_')) ok = false;
  if (ok) {
    snprintf(g_pkg, sizeof g_pkg, "%s", cmd);
    snprintf(g_dir0, sizeof g_dir0, "/storage/emulated/0/Android/data/%s/files/", cmd);
    snprintf(g_dir1, sizeof g_dir1, "/data/data/%s/files/", cmd);
  }
  if (const char *e = getenv("WIPEFX_DIR")) { snprintf(g_dir0, sizeof g_dir0, "%s/", e); snprintf(g_dir1, sizeof g_dir1, "%s/", e); snprintf(g_dir2, sizeof g_dir2, "%s/", e); }   // debug / tests
}

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static void logf_(const char *fmt, ...) {
  char msg[400];
  va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
  char line[460];
  snprintf(line, sizeof line, "[%8.3f] %s\n", now_sec() - t0(), msg);
#ifdef __ANDROID__
  __android_log_print(ANDROID_LOG_INFO, "2KWipeFX", "%s", msg);
#endif
  pthread_mutex_lock(&g_mu);
  // Lines that cannot be written yet (storage not mounted early in start-up, folder missing) wait here and go out with the next write.
  static char pend[24][460]; static int npend = 0;
  if (npend < 24) snprintf(pend[npend++], sizeof pend[0], "%s", line);
  FILE *f = nullptr;
  for (int k = 0; k < 3 && !f; k++) {
    char path[340]; snprintf(path, sizeof path, "%swipefx.log", dir_of(k));
    f = fopen(path, "a");
    if (!f) { char d[340]; snprintf(d, sizeof d, "%s", dir_of(k)); size_t n = strlen(d); if (n > 1) d[n - 1] = 0; mkdir(d, 0777); f = fopen(path, "a"); }
  }
  if (f) { for (int i = 0; i < npend; i++) fputs(pend[i], f); npend = 0; fclose(f); }
  pthread_mutex_unlock(&g_mu);
}

// ---------------------------------------------------------------- config (wipefx.cfg, re-read when the file changes)
//   mode=log        only log (default)
//   mode=skip       EXPERIMENTAL: Wipe_Update gets a huge time step, so wipes finish at once
//   mode=redirect   EXPERIMENTAL: FlowState_TeamWipe runs another wipe instead (redirect=whiteflash|warp|player)
//   skipdt=100      time step used by mode=skip, seconds
enum Mode { M_LOG, M_SKIP, M_REDIRECT };
enum Redir { R_WHITEFLASH, R_WARP, R_PLAYER };
static volatile int g_mode = M_LOG, g_redir = R_WHITEFLASH;
static volatile float g_skipdt = 100.f;

static void cfg_load() {
  for (int k = 0; k < 3; k++) {
    char path[340]; snprintf(path, sizeof path, "%swipefx.cfg", dir_of(k));
    FILE *f = fopen(path, "r"); if (!f) continue;
    int mode = M_LOG, redir = R_WHITEFLASH; float dt = 100.f; char line[160];
    while (fgets(line, sizeof line, f)) {
      char *eq = strchr(line, '='); if (!eq) continue;
      *eq = 0; char *v = eq + 1; v[strcspn(v, "\r\n ")] = 0;
      if (!strcmp(line, "mode")) mode = !strcmp(v, "skip") ? M_SKIP : (!strcmp(v, "redirect") ? M_REDIRECT : M_LOG);
      else if (!strcmp(line, "redirect")) redir = !strcmp(v, "warp") ? R_WARP : (!strcmp(v, "player") ? R_PLAYER : R_WHITEFLASH);
      else if (!strcmp(line, "skipdt")) dt = (float)atof(v);
    }
    fclose(f);
    if (mode != g_mode || redir != g_redir || dt != g_skipdt) logf_("config: mode=%d redirect=%d skipdt=%.1f", mode, redir, dt);
    g_mode = mode; g_redir = redir; g_skipdt = dt > 0.f ? dt : 100.f;
    return;
  }
}
static void cfg_refresh() {                        // cheap: at most one stat() per second
  static double next = 0; static time_t mt = 0;
  double t = now_sec(); if (t < next) return; next = t + 1.0;
  for (int k = 0; k < 3; k++) {
    char path[340]; snprintf(path, sizeof path, "%swipefx.cfg", dir_of(k));
    struct stat st; if (stat(path, &st) == 0) { if (st.st_mtime != mt) { mt = st.st_mtime; cfg_load(); } return; }
  }
}

// ---------------------------------------------------------------- "episodes": one log line when a function starts being called, one when it stops
struct Ep { const char *name; double start, last; int n; };
static Ep g_ep[40]; static int g_nep = 0;
static void note(const char *name) {
  double t = now_sec();
  pthread_mutex_lock(&g_mu);
  Ep *e = nullptr;
  for (int i = 0; i < g_nep; i++) if (g_ep[i].name == name) { e = &g_ep[i]; break; }
  if (!e && g_nep < 40) { e = &g_ep[g_nep++]; e->name = name; e->n = 0; e->last = -10; e->start = 0; }
  if (!e) { pthread_mutex_unlock(&g_mu); return; }
  bool fresh = (t - e->last) > 0.5;                // a gap > 0.5 s starts a new episode
  double pS = e->start, pL = e->last; int pN = e->n;
  if (fresh) { e->start = t; e->n = 0; }
  e->last = t; e->n++;
  pthread_mutex_unlock(&g_mu);
  if (fresh) {
    if (pN > 0) logf_("%s: ended (%d calls, %.2f s)", name, pN, pL - pS);
    logf_("%s: begin", name);
  }
}

// ---------------------------------------------------------------- hooks
// All signatures come from the mangled names. Unknown return types are passed through as uint64 (x0), which is safe for void too.
typedef uint64_t (*Fn0)();
#define HOOK0(ID) \
  static Fn0 o_##ID = nullptr; \
  static uint64_t h_##ID() { note(#ID); return o_##ID(); }
#define HOOK0_CHANGE(ID) \
  static Fn0 o_##ID = nullptr; \
  static uint64_t h_##ID() { uint64_t r = o_##ID(); static int last = -1; int v = (int)(r & 0xff); \
                             if (v != last) { last = v; logf_(#ID " -> %d", v); } return r; }

HOOK0(FlowState_PlayerWipe)
HOOK0(FlowState_WarpWipe)
HOOK0(FlowState_WhiteflashWipe)
HOOK0(FlowState_HalfTimeWipe)
HOOK0(FlowState_HalfTimeOutroWipe)
HOOK0(FlowState_HalfTimeSegmentWipe)
HOOK0(FlowState_AroundTheLeagueWipe)
HOOK0(Wipe_InitModule)
HOOK0(Wipe_DeinitModule)
HOOK0(InstantReplay_StopPlayback)
HOOK0(HighlightPackage_PlayPackage)
HOOK0(PresentationFlow_SkipPregame)
HOOK0(Presentation_AllowPregame)
HOOK0(PregameHype_Start)
HOOK0_CHANGE(InstantReplay_IsPlayingBack)
HOOK0_CHANGE(HighlightReel_IsPlaying)

static Fn0 o_FlowState_TeamWipe = nullptr;
static uint64_t h_FlowState_TeamWipe() {
  note("FlowState_TeamWipe");
  cfg_refresh();
  if (g_mode == M_REDIRECT) {                      // EXPERIMENTAL: run another built-in wipe instead of the team shield
    Fn0 alt = g_redir == R_WARP ? o_FlowState_WarpWipe : (g_redir == R_PLAYER ? o_FlowState_PlayerWipe : o_FlowState_WhiteflashWipe);
    if (alt) return alt();
  }
  return o_FlowState_TeamWipe();
}

static void (*o_Wipe_Update)(void *, float) = nullptr;                         // Wipe_Update(WIPE*, float dt)
static void h_Wipe_Update(void *w, float dt) {
  note("Wipe_Update");
  cfg_refresh();
  if (g_mode == M_SKIP) dt = g_skipdt;             // EXPERIMENTAL: the game itself finishes the wipe in one step
  o_Wipe_Update(w, dt);
}

static uint64_t (*o_InstantReplay_StartPlayback)(int) = nullptr;
static uint64_t h_InstantReplay_StartPlayback(int a) { logf_("InstantReplay_StartPlayback(%d)", a); return o_InstantReplay_StartPlayback(a); }
static uint64_t (*o_HighlightReel_SkipToHighlight)(int) = nullptr;
static uint64_t h_HighlightReel_SkipToHighlight(int a) { logf_("HighlightReel_SkipToHighlight(%d)", a); return o_HighlightReel_SkipToHighlight(a); }

struct HookDef { const char *sym; void *hook; void **orig; };
#define H(SYM, ID) { SYM, (void *)h_##ID, (void **)&o_##ID }
static const HookDef HOOKS[] = {
  H("_Z18FlowState_TeamWipev",             FlowState_TeamWipe),
  H("_Z20FlowState_PlayerWipev",           FlowState_PlayerWipe),
  H("_Z18FlowState_WarpWipev",             FlowState_WarpWipe),
  H("_Z24FlowState_WhiteflashWipev",       FlowState_WhiteflashWipe),
  H("_Z22FlowState_HalfTimeWipev",         FlowState_HalfTimeWipe),
  H("_Z27FlowState_HalfTimeOutroWipev",    FlowState_HalfTimeOutroWipe),
  H("_Z29FlowState_HalfTimeSegmentWipev",  FlowState_HalfTimeSegmentWipe),
  H("_Z29FlowState_AroundTheLeagueWipev",  FlowState_AroundTheLeagueWipe),
  H("_Z11Wipe_UpdateP4WIPEf",              Wipe_Update),
  H("_Z15Wipe_InitModulev",                Wipe_InitModule),
  H("_Z17Wipe_DeinitModulev",              Wipe_DeinitModule),
  H("_Z27InstantReplay_StartPlaybacki",    InstantReplay_StartPlayback),
  H("_Z26InstantReplay_StopPlaybackv",     InstantReplay_StopPlayback),
  H("_Z27InstantReplay_IsPlayingBackv",    InstantReplay_IsPlayingBack),
  H("_Z28HighlightPackage_PlayPackagev",   HighlightPackage_PlayPackage),
  H("_Z29HighlightReel_SkipToHighlighti",  HighlightReel_SkipToHighlight),
  H("_Z23HighlightReel_IsPlayingv",        HighlightReel_IsPlaying),
  H("_Z28PresentationFlow_SkipPregamev",   PresentationFlow_SkipPregame),
  H("_Z25Presentation_AllowPregamev",      Presentation_AllowPregame),
  H("_Z17PregameHype_Startv",              PregameHype_Start),
};
static const int NHOOKS = (int)(sizeof HOOKS / sizeof HOOKS[0]);

// ---------------------------------------------------------------- finding the game lib
static const char *KNOWN_NAME = "libnba2k20_clean_opt.so";
static const char *PROBE_SYM  = "_Z15Wipe_InitModulev";
static char g_gamePath[320];

struct Cand { char path[48][320]; int n; };
static int cand_cb(struct dl_phdr_info *info, size_t, void *data) {
  Cand *c = (Cand *)data; const char *n = info->dlpi_name;
  if (!n || n[0] != '/' || c->n >= 48) return 0;
  if (!strncmp(n, "/system/", 8) || !strncmp(n, "/apex/", 6) || !strncmp(n, "/vendor/", 8) || !strncmp(n, "/product/", 9) ||
      !strncmp(n, "/system_ext/", 12) || !strncmp(n, "/odm/", 5)) return 0;
  snprintf(c->path[c->n++], sizeof c->path[0], "%s", n);
  return 0;
}
static void *open_game() {
  if (void *h = dlopen(KNOWN_NAME, RTLD_NOW | RTLD_NOLOAD)) { snprintf(g_gamePath, sizeof g_gamePath, "%s", KNOWN_NAME); return h; }
  static Cand cand; cand.n = 0;
  dl_iterate_phdr(cand_cb, &cand);                 // collect first, dlopen after it returned (it holds the loader lock)
  Dl_info self = {}; bool haveSelf = dladdr((void *)&open_game, &self) && self.dli_fname;
  for (int i = 0; i < cand.n; i++) {
    const char *p = cand.path[i];
    if (strstr(p, "wipefx") || (haveSelf && !strcmp(p, self.dli_fname))) continue;
    void *h = dlopen(p, RTLD_NOW | RTLD_NOLOAD); if (!h) continue;
    if (dlsym(h, PROBE_SYM)) { snprintf(g_gamePath, sizeof g_gamePath, "%s", p); return h; }
    dlclose(h);
  }
  return nullptr;
}

static void *installer(void *) {
  void *h = nullptr;
  for (int i = 0; i < 6000 && !h; i++) {           // wait up to ~2 min for the game lib
    h = open_game();
    if (!h) usleep(20 * 1000);
  }
  if (!h) { logf_("game lib not found"); return nullptr; }
  logf_("game lib: %s (%s)", g_gamePath, g_pkg);
  cfg_load();
  int ok = 0;
  for (int i = 0; i < NHOOKS; i++) {
    void *t = dlsym(h, HOOKS[i].sym);
    if (!t) { logf_("missing: %s", HOOKS[i].sym); continue; }
    A64HookFunction(t, HOOKS[i].hook, HOOKS[i].orig);
    if (*HOOKS[i].orig) ok++; else logf_("hook failed: %s", HOOKS[i].sym);
  }
  logf_("hooks installed: %d / %d  (mode=%d)", ok, NHOOKS, g_mode);
  return nullptr;
}

__attribute__((constructor)) static void wipefx_init() {
  init_paths();
  if (!g_mainProc) return;                         // only the game process
  logf_("wipefx v" VERSION " loaded | package %s", g_pkg);
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  pthread_create(&th, &at, installer, nullptr);
}

#ifdef WIPEFX_TEST
extern "C" void wipefx_test_calls() {              // host test only: drives the hooks without a game
  h_FlowState_TeamWipe(); h_FlowState_TeamWipe(); usleep(700 * 1000); h_FlowState_TeamWipe();
  h_Wipe_Update(nullptr, 0.016f); h_InstantReplay_StartPlayback(3); h_InstantReplay_IsPlayingBack(); h_InstantReplay_IsPlayingBack();
}
#endif
