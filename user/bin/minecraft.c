/* user/bin/minecraft.c - Native Monis Minecraft 1.18 Launcher (Rail GUI + Microsoft OAuth + Official 1.18 Downloader).
 *
 * - Strictly targets Minecraft Java Edition 1.18 (the Monis-optimized version).
 * - Original geometric Monis Voxel Cube logo (no trademarked Mojang artwork).
 * - Real Microsoft OAuth 2.0 Device-Code login screen (McAuth.java -> Xbox Live -> XSTS -> Minecraft Services)
 *   plus Offline Dev mode for rapid local testing.
 * - Automatically detects dev files (/linux/opt/minecraft) OR user-downloaded official 1.18 (/tmp/mc-118).
 */
#include <gui.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <monis.h>
#include <monis/i18n.h>

static char cp_buf[65536];

#define CFG_PATH "/home/minecraft/launcher.cfg"
#define ACC_PATH "/home/minecraft/account.cfg"

static char cfg_user[32] = "MonisPlayer";
static int  cfg_ram_gb = 3;
static int  cfg_render_dist = 8;
static int  cfg_perf_mode = 0; /* 0 = 1080p Native, 1 = 720p, 2 = 540p */
static bool nv_hw_ready = false;
static bool nv_fence_verified = false;
static char nv_gpu_label[64] = "";

static void detect_nvidia_hw(void)
{
    nv_hw_ready = false;
    nv_fence_verified = false;
    nv_gpu_label[0] = 0;
    FILE *f = fopen("/proc/nv", "r");
    if (!f)
        return;
    char line[256], name[48] = "";
    int temp_c = 0;
    bool fence_ok = false, gr_ok = false;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "GPU      : ", 11) == 0) {
            snprintf(name, sizeof name, "%s", line + 11);
            char *par = strchr(name, '(');
            if (par && par > name) par[-1] = 0;
        } else if (strncmp(line, "Thermal  : ", 11) == 0) {
            temp_c = atoi(line + 11);
        } else if (strstr(line, "gr=0x0 ")) {
            gr_ok = true;
        } else if (strstr(line, "hw_fence=0x1337c0de")) {
            fence_ok = true;
        } else if (strstr(line, "GSP-RM 535.113.01 ONLINE")) {
            nv_hw_ready = true;
        }
    }
    nv_fence_verified = (fence_ok && gr_ok);
    fclose(f);
    if (nv_hw_ready) {
        if (name[0] && temp_c > 0)
            snprintf(nv_gpu_label, sizeof nv_gpu_label, "%s | Hardware 3D | %d C", name, temp_c);
        else if (name[0])
            snprintf(nv_gpu_label, sizeof nv_gpu_label, "%s | Hardware 3D (GSP-RM)", name);
    }
}

/* Verified Microsoft account state */
static bool acc_signed_in = false;
static char acc_name[32]  = "";
static char acc_uuid[40]  = "";
static char acc_token[2048] = "";

static void load_account_cfg(void)
{
    acc_signed_in = false;
    acc_name[0] = acc_uuid[0] = acc_token[0] = 0;
    FILE *f = fopen(ACC_PATH, "r");
    if (!f)
        return;
    char line[2200];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "name=", 5) == 0)
            snprintf(acc_name, sizeof acc_name, "%s", line + 5);
        else if (strncmp(line, "uuid=", 5) == 0)
            snprintf(acc_uuid, sizeof acc_uuid, "%s", line + 5);
        else if (strncmp(line, "token=", 6) == 0)
            snprintf(acc_token, sizeof acc_token, "%s", line + 6);
    }
    fclose(f);
    if (acc_name[0] && acc_uuid[0] && acc_token[0]) {
        acc_signed_in = true;
        snprintf(cfg_user, sizeof cfg_user, "%s", acc_name);
    }
}

static void load_launcher_cfg(int default_ram_gb)
{
    cfg_ram_gb = default_ram_gb;
    FILE *f = fopen(CFG_PATH, "r");
    if (!f)
        return;
    char line[64];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "user=", 5) == 0 && line[5])
            snprintf(cfg_user, sizeof cfg_user, "%s", line + 5);
        else if (strncmp(line, "ram=", 4) == 0) {
            int r = atoi(line + 4);
            if (r >= 1 && r <= 4) cfg_ram_gb = r;
        } else if (strncmp(line, "rd=", 3) == 0) {
            int rd = atoi(line + 3);
            if (rd >= 4 && rd <= 12) cfg_render_dist = rd;
        } else if (strncmp(line, "perf=", 5) == 0) {
            int pm = atoi(line + 5);
            if (pm >= 0 && pm <= 2) cfg_perf_mode = pm;
        }
    }
    fclose(f);
}

static void save_launcher_cfg(void)
{
    mkdir("/home/minecraft", 0755);
    FILE *f = fopen(CFG_PATH, "w");
    if (!f)
        return;
    fprintf(f, "user=%s\nram=%d\nrd=%d\nperf=%d\n",
            cfg_user[0] ? cfg_user : "MonisPlayer", cfg_ram_gb, cfg_render_dist, cfg_perf_mode);
    fclose(f);
}

static void ensure_default_options(int chunk_threads, int render_dist, int perf_mode)
{
    /* Only run native 1080p when NVIDIA GSP-RM is online; keep fast 540p 2x scaled on llvmpipe fallback */
    int eff_mode = (!nv_hw_ready && perf_mode == 0) ? 2 : perf_mode;
    int ow = (eff_mode == 0) ? 1920 : (eff_mode == 1 ? 1280 : 960);
    int oh = (eff_mode == 0) ? 1080 : (eff_mode == 1 ? 720 : 540);
    int sim_dist = nv_hw_ready ? render_dist : 5;
    if (eff_mode == 2) {
        FILE *tf = fopen("/tmp/mc-scale2x", "w");
        if (tf) { fputs("2\n", tf); fclose(tf); }
    } else {
        unlink("/tmp/mc-scale2x");
    }
    struct stat st;
    if (stat("/home/minecraft/options.txt", &st) != 0) {
        FILE *f = fopen("/home/minecraft/options.txt", "w");
        if (f) {
            fprintf(f,
                "version:2860\n"
                "autoJump:true\n"
                "enableVsync:false\n"
                "entityShadows:false\n"
                "fullscreen:false\n"
                "graphicsMode:0\n"
                "ao:0\n"
                "biomeBlendRadius:0\n"
                "renderClouds:false\n"
                "renderDistance:%d\n"
                "simulationDistance:%d\n"
                "entityDistanceScaling:0.5\n"
                "maxFps:260\n"
                "mipmapLevels:0\n"
                "particles:2\n"
                "overrideWidth:%d\n"
                "overrideHeight:%d\n"
                "guiScale:2\n"
                "narrator:0\n"
                "skipMultiplayerWarning:true\n"
                "tutorialStep:none\n",
                render_dist, sim_dist, ow, oh);
            fclose(f);
        }
    } else {
        /* Keep overrideWidth/overrideHeight synced with launcher resolution mode */
        FILE *f = fopen("/home/minecraft/options.txt", "r");
        if (f) {
            static char optbuf[16384], outbuf[16384];
            size_t n = fread(optbuf, 1, sizeof(optbuf) - 1, f);
            optbuf[n] = '\0';
            fclose(f);
            size_t opos = 0;
            char *p = optbuf;
            bool saw_w = false, saw_h = false;
            while (*p && opos + 128 < sizeof(outbuf)) {
                char *nl = strchr(p, '\n');
                size_t llen = nl ? (size_t)(nl - p) : strlen(p);
                if (strncmp(p, "overrideWidth:", 14) == 0) {
                    opos += (size_t)snprintf(outbuf + opos, sizeof(outbuf) - opos, "overrideWidth:%d\n", ow);
                    saw_w = true;
                } else if (strncmp(p, "overrideHeight:", 15) == 0) {
                    opos += (size_t)snprintf(outbuf + opos, sizeof(outbuf) - opos, "overrideHeight:%d\n", oh);
                    saw_h = true;
                } else if (opos + llen + 2 < sizeof(outbuf)) {
                    memcpy(outbuf + opos, p, llen);
                    opos += llen;
                    outbuf[opos++] = '\n';
                }
                if (!nl) break;
                p = nl + 1;
            }
            if (!saw_w && opos + 32 < sizeof(outbuf))
                opos += (size_t)snprintf(outbuf + opos, sizeof(outbuf) - opos, "overrideWidth:%d\n", ow);
            if (!saw_h && opos + 32 < sizeof(outbuf))
                opos += (size_t)snprintf(outbuf + opos, sizeof(outbuf) - opos, "overrideHeight:%d\n", oh);
            FILE *wf = fopen("/home/minecraft/options.txt", "w");
            if (wf) {
                fwrite(outbuf, 1, opos, wf);
                fclose(wf);
            }
        }
    }
    /* Always write llvmpipe-tuned Sodium options */
    FILE *sf = fopen("/home/minecraft/config/sodium-options.json", "w");
    if (sf) {
        fprintf(sf,
            "{\n"
            "  \"quality\": {\n"
            "    \"weather_quality\": \"FAST\",\n"
            "    \"leaves_quality\": \"FAST\",\n"
            "    \"enable_vignette\": false\n"
            "  },\n"
            "  \"advanced\": {\n"
            "    \"enable_memory_tracing\": false,\n"
            "    \"use_advanced_staging_buffers\": %s,\n"
            "    \"disable_incompatible_mod_warnings\": true\n"
            "  },\n"
            "  \"performance\": {\n"
            "    \"chunk_builder_threads\": %d,\n"
            "    \"always_defer_chunk_updates\": true,\n"
            "    \"animate_only_visible_textures\": true,\n"
            "    \"use_entity_culling\": true,\n"
            "    \"use_fog_occlusion\": true,\n"
            "    \"use_block_face_culling\": true,\n"
            "    \"use_compact_vertex_format\": true,\n"
            "    \"use_translucent_face_sorting\": false,\n"
            "    \"use_no_error_g_l_context\": true\n"
            "  }\n"
            "}\n",
            nv_hw_ready ? "true" : "false",
            chunk_threads);
        fclose(sf);
    }
}

static const char *find_mc_root(int *out_fabric)
{
    struct stat st;
    if (stat("/linux/opt/minecraft/versions/1.18/1.18.jar", &st) == 0) {
        if (out_fabric)
            *out_fabric = (stat("/linux/opt/minecraft/fabric_classpath.txt", &st) == 0) ? 1 : 0;
        return "/linux/opt/minecraft";
    }
    if (stat("/tmp/mc-118/versions/1.18/1.18.jar", &st) == 0 &&
        stat("/tmp/mc-118/classpath.txt", &st) == 0) {
        if (out_fabric) *out_fabric = 0;
        return "/tmp/mc-118";
    }
    if (out_fabric) *out_fabric = 0;
    return NULL;
}

static int launch_minecraft(const char *user, int ram_gb, int render_dist)
{
    detect_nvidia_hw();
    int use_fabric = 0;
    const char *mc_root = find_mc_root(&use_fabric);
    if (!mc_root)
        return 1;

    struct sysinfo si;
    memset(&si, 0, sizeof si);
    sysinfo(&si);
    int ncpu = si.ncpus > 0 ? (int)si.ncpus : 4;
    int lp_threads = ncpu >= 8 ? ncpu / 2 : (ncpu > 2 ? ncpu - 1 : 2);
    int chunk_threads = ncpu >= 8 ? 2 : 1;
    char xmx[16];
    snprintf(xmx, sizeof xmx, "%dG", ram_gb);

    mkdir("/home/minecraft", 0755);
    mkdir("/home/minecraft/logs", 0755);
    mkdir("/home/minecraft/config", 0755);
    mkdir("/home/minecraft/mods", 0755);
    mkdir("/home/logs", 0755);
    mkdir("/tmp/xdg", 0755);
    ensure_default_options(chunk_threads, render_dist, cfg_perf_mode);

    char cp_path[128];
    snprintf(cp_path, sizeof cp_path, "%s/%s", mc_root,
             use_fabric ? "fabric_classpath.txt" : "classpath.txt");
    FILE *f = fopen(cp_path, "r");
    if (!f)
        return 1;
    size_t n = fread(cp_buf, 1, sizeof(cp_buf) - 1, f);
    fclose(f);
    cp_buf[n] = '\0';
    cp_buf[strcspn(cp_buf, "\r\n")] = '\0';

    FILE *af = fopen("/tmp/mc.args", "w");
    if (!af)
        return 1;
    fprintf(af, "-cp\n%s\n", cp_buf);
    fclose(af);

    FILE *cf = fopen("/tmp/.XCompose", "w");
    if (cf) {
        fputs("<Multi_key> <space> <space> : \" \" nobreakspace\n", cf);
        fclose(cf);
    }

    FILE *sf = fopen("/tmp/mc.sh", "w");
    if (!sf)
        return 1;
    fprintf(sf,
        "#!/linux/bin/bash\n"
        "cd /home/minecraft\n"
        "/linux/bin/busybox mkdir -p /home/minecraft/.fabric /home/minecraft/logs /home/minecraft/config /home/minecraft/.mesa_cache /tmp/mc-glfw\n"
        "/linux/bin/busybox ln -sf /linux/opt/minecraft/natives/libglfw_wayland.so /tmp/mc-glfw/libglfw.so.3\n"
        "if [ -d %s/fabric_cache/remappedJars ] && [ ! -e /home/minecraft/.fabric/remappedJars ]; then\n"
        "  /linux/bin/busybox ln -s %s/fabric_cache/remappedJars /home/minecraft/.fabric/remappedJars\n"
        "fi\n"
        "if [ -d %s/fabric_cache/processedMods ] && [ ! -e /home/minecraft/.fabric/processedMods ]; then\n"
        "  /linux/bin/busybox ln -s %s/fabric_cache/processedMods /home/minecraft/.fabric/processedMods\n"
        "fi\n"
        "export LD_LIBRARY_PATH=/tmp/mc-glfw:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib/server:/linux/usr/lib/x86_64-linux-gnu:/linux/opt/minecraft/natives\n"
        "export JAVA_HOME=/linux/usr/lib/jvm/java-21-openjdk-amd64\n"
        "export XDG_RUNTIME_DIR=/tmp/xdg\n"
        "export WAYLAND_DISPLAY=wayland-0\n"
        "export XCOMPOSEFILE=/tmp/.XCompose\n"
        "export EGL_PLATFORM=wayland\n"
        "%s"
        "export LP_NUM_THREADS=%d\n"
        "export LP_PERF=no_mipmap,no_mip_linear,no_rho_approx,no_linear\n"
        "export LIBGL_DRIVERS_PATH=/linux/usr/lib/x86_64-linux-gnu/dri\n"
        "export __EGL_VENDOR_LIBRARY_FILENAMES=/linux/usr/share/glvnd/egl_vendor.d/50_mesa.json\n"
        "export MESA_GL_VERSION_OVERRIDE=4.5\n"
        "export MESA_GLSL_VERSION_OVERRIDE=450\n"
        "export MESA_NO_ERROR=1\n"
        "export MESA_SHADER_CACHE_DIR=/home/minecraft/.mesa_cache\n"
        "export ALSOFT_DRIVERS=alsa\n"
        "export HOME=/home\n"
        "export PATH=/linux/usr/bin:/linux/bin:/bin\n"
        "exec /linux/usr/lib/jvm/java-21-openjdk-amd64/bin/java \\\n"
        "  -Xmx%s -Xms512M \\\n"
        "  -XX:+ErrorFileToStderr \\\n"
        "  -XX:+UseG1GC -XX:MaxGCPauseMillis=15 -XX:+ParallelRefProcEnabled -XX:+UnlockExperimentalVMOptions -XX:G1NewSizePercent=25 -XX:G1ReservePercent=20 -XX:G1HeapRegionSize=8M \\\n"
        "  -Djava.library.path=/linux/opt/minecraft/natives \\\n"
        "  -Dorg.lwjgl.librarypath=/linux/opt/minecraft/natives \\\n"
        "  -Dorg.lwjgl.glfw.libname=/linux/usr/lib/x86_64-linux-gnu/libglfw_monis.so \\\n"
        "  -Dorg.lwjgl.openal.libname=/linux/usr/lib/x86_64-linux-gnu/libopenal.so.1 \\\n"
        "  -Dorg.lwjgl.opengl.libname=/linux/usr/lib/x86_64-linux-gnu/libGL.so.1 \\\n"
        "  -Dorg.lwjgl.util.NoChecks=true \\\n"
        "%s"
        "%s"
        "  @/tmp/mc.args \\\n"
        "  %s \\\n"
        "  --version 1.18 \\\n"
        "  --gameDir /home/minecraft \\\n"
        "  --assetsDir %s/assets \\\n"
        "  --assetIndex 1.18 \\\n"
        "  --username '%s' \\\n"
        "%s"
        "  --accessToken '%s' \\\n"
        "  --userType %s 2>/home/minecraft/logs/stderr.log\n",
        mc_root, mc_root, mc_root, mc_root,
        nv_fence_verified
            ? "export GALLIUM_DRIVER=nouveau\nexport mesa_glthread=false\n"
            : "export LIBGL_ALWAYS_SOFTWARE=1\nexport GALLIUM_DRIVER=llvmpipe\n",
        lp_threads, xmx,
        acc_signed_in ? "" :
            "  -Dminecraft.api.auth.host=http://127.0.0.1:1 \\\n"
            "  -Dminecraft.api.account.host=http://127.0.0.1:1 \\\n"
            "  -Dminecraft.api.session.host=http://127.0.0.1:1 \\\n"
            "  -Dminecraft.api.services.host=http://127.0.0.1:1 \\\n",
        use_fabric ?
            "  -Dfabric.gameJarPath=/linux/opt/minecraft/versions/1.18/1.18.jar \\\n"
            "  -Dfabric.addMods=/linux/opt/minecraft/mods \\\n"
            "  -Dfabric.skipMcProvider=false \\\n" : "",
        use_fabric ? "net.fabricmc.loader.impl.launch.knot.KnotClient" : "net.minecraft.client.main.Main",
        mc_root,
        acc_signed_in ? acc_name : (user && user[0] ? user : "MonisPlayer"),
        acc_signed_in ? "  --uuid '" : "",
        acc_signed_in ? acc_token : "0",
        acc_signed_in ? "msa" : "legacy");
    if (acc_signed_in) {
        /* Re-emit clean script with --uuid included properly */
        fclose(sf);
        sf = fopen("/tmp/mc.sh", "w");
        if (sf) {
            fprintf(sf,
                "#!/linux/bin/bash\n"
                "cd /home/minecraft\n"
                "/linux/bin/busybox mkdir -p /home/minecraft/.fabric /home/minecraft/logs /home/minecraft/config /home/minecraft/.mesa_cache /tmp/mc-glfw\n"
                "/linux/bin/busybox ln -sf /linux/opt/minecraft/natives/libglfw_wayland.so /tmp/mc-glfw/libglfw.so.3\n"
                "if [ -d %s/fabric_cache/remappedJars ] && [ ! -e /home/minecraft/.fabric/remappedJars ]; then\n"
                "  /linux/bin/busybox ln -s %s/fabric_cache/remappedJars /home/minecraft/.fabric/remappedJars\n"
                "fi\n"
                "if [ -d %s/fabric_cache/processedMods ] && [ ! -e /home/minecraft/.fabric/processedMods ]; then\n"
                "  /linux/bin/busybox ln -s %s/fabric_cache/processedMods /home/minecraft/.fabric/processedMods\n"
                "fi\n"
                "export LD_LIBRARY_PATH=/tmp/mc-glfw:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib/server:/linux/usr/lib/x86_64-linux-gnu:/linux/opt/minecraft/natives\n"
                "export JAVA_HOME=/linux/usr/lib/jvm/java-21-openjdk-amd64\n"
                "export XDG_RUNTIME_DIR=/tmp/xdg WAYLAND_DISPLAY=wayland-0 XCOMPOSEFILE=/tmp/.XCompose\n"
                "export EGL_PLATFORM=wayland %s LP_NUM_THREADS=%d LP_PERF=no_mipmap,no_mip_linear,no_rho_approx,no_linear\n"
                "export LIBGL_DRIVERS_PATH=/linux/usr/lib/x86_64-linux-gnu/dri __EGL_VENDOR_LIBRARY_FILENAMES=/linux/usr/share/glvnd/egl_vendor.d/50_mesa.json\n"
                "export MESA_GL_VERSION_OVERRIDE=4.5 MESA_GLSL_VERSION_OVERRIDE=450 MESA_NO_ERROR=1 MESA_SHADER_CACHE_DIR=/home/minecraft/.mesa_cache ALSOFT_DRIVERS=alsa HOME=/home\n"
                "exec /linux/usr/lib/jvm/java-21-openjdk-amd64/bin/java -Xmx%s -Xms512M -XX:+ErrorFileToStderr -XX:+UseG1GC -XX:MaxGCPauseMillis=15 -XX:+ParallelRefProcEnabled -XX:+UnlockExperimentalVMOptions -XX:G1NewSizePercent=25 -XX:G1ReservePercent=20 -XX:G1HeapRegionSize=8M \\\n"
                "  -Djava.library.path=/linux/opt/minecraft/natives -Dorg.lwjgl.librarypath=/linux/opt/minecraft/natives \\\n"
                "  -Dorg.lwjgl.glfw.libname=/linux/usr/lib/x86_64-linux-gnu/libglfw_monis.so -Dorg.lwjgl.openal.libname=/linux/usr/lib/x86_64-linux-gnu/libopenal.so.1 \\\n"
                "  -Dorg.lwjgl.opengl.libname=/linux/usr/lib/x86_64-linux-gnu/libGL.so.1 -Dorg.lwjgl.util.NoChecks=true \\\n"
                "  %s @/tmp/mc.args %s --version 1.18 --gameDir /home/minecraft --assetsDir %s/assets --assetIndex 1.18 --username '%s' --uuid '%s' --accessToken '%s' --userType msa\n",
                mc_root, mc_root, mc_root, mc_root,
                nv_fence_verified
                    ? "GALLIUM_DRIVER=nouveau mesa_glthread=false"
                    : "LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe",
                lp_threads, xmx,
                use_fabric ? "-Dfabric.gameJarPath=/linux/opt/minecraft/versions/1.18/1.18.jar -Dfabric.addMods=/linux/opt/minecraft/mods -Dfabric.skipMcProvider=false" : "",
                use_fabric ? "net.fabricmc.loader.impl.launch.knot.KnotClient" : "net.minecraft.client.main.Main",
                mc_root, acc_name, acc_uuid, acc_token);
        }
    }
    if (sf)
        fclose(sf);

    char *bargv[] = { "/linux/bin/bash", "/tmp/mc.sh", NULL };
    execv("/linux/bin/bash", bargv);
    return 127;
}

/* Simple original Monis isometric voxel-cube launcher emblem (52x52) */
static void draw_monis_cube_logo(struct surface *s, int x, int y)
{
    gfx_rrect(s, x, y, 52, 52, 12, 0x1E222B, 255);
    gfx_rrect_outline(s, x, y, 52, 52, 12, THEME_ACCENT, 200);
    int cx = x + 26, cy = y + 26;
    /* Top amber face (diamond filled with horizontal scanlines) */
    for (int dy = -12; dy <= 0; dy++) {
        int hw = (dy + 12) * 14 / 12;
        gfx_fill(s, cx - hw, cy + dy - 4, hw * 2 + 1, 1, THEME_ACCENT);
    }
    for (int dy = 1; dy <= 6; dy++) {
        int hw = (6 - dy) * 14 / 6;
        gfx_fill(s, cx - hw, cy + dy - 4, hw * 2 + 1, 1, THEME_ACCENT);
    }
    /* Left face (warm dark bronze) & Right face (slate charcoal) */
    for (int row = 0; row < 14; row++) {
        int ly = cy - 3 + row;
        gfx_fill(s, cx - 13, ly + row / 3, 13, 1, 0xB46B1E);
        gfx_fill(s, cx + 1,  ly + row / 3, 13, 1, 0x3A4152);
    }
    /* Crisp geometric wireframe highlight */
    gfx_line_aa(s, cx, cy - 16, cx + 14, cy - 4, 0xFFF3D1, 220);
    gfx_line_aa(s, cx, cy - 16, cx - 14, cy - 4, 0xFFF3D1, 220);
    gfx_line_aa(s, cx, cy + 2, cx, cy + 16, 0x111318, 220);
}

static pid_t dl_pid = -1;
static int   dl_pct = 0;
static char  dl_msg[96] = "";

static void start_download_118(void)
{
    if (dl_pid > 0)
        return;
    unlink("/tmp/mc-dl-status.txt");
    dl_pct = 1;
    snprintf(dl_msg, sizeof dl_msg, "Starting official Mojang 1.18 download...");
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = {
            "/linux/bin/bash", "-c",
            "export LD_LIBRARY_PATH=/linux/usr/lib/jvm/java-21-openjdk-amd64/lib:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib/server:/linux/usr/lib/x86_64-linux-gnu; "
            "export JAVA_HOME=/linux/usr/lib/jvm/java-21-openjdk-amd64; "
            "exec /linux/usr/lib/jvm/java-21-openjdk-amd64/bin/java /linux/usr/share/monis/McDownload118.java /tmp/mc-118",
            NULL
        };
        execv(argv[0], argv);
        _exit(127);
    }
    dl_pid = pid;
}

static void poll_download(void)
{
    if (dl_pid <= 0)
        return;
    FILE *f = fopen("/tmp/mc-dl-status.txt", "r");
    if (f) {
        char line[128];
        if (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            char *bar = strchr(line, '|');
            if (bar) {
                *bar = 0;
                dl_pct = atoi(line);
                snprintf(dl_msg, sizeof dl_msg, "%s", bar + 1);
            }
        }
        fclose(f);
    }
    int st = 0;
    if (waitpid(dl_pid, &st, WNOHANG) > 0) {
        dl_pid = -1;
        if (dl_pct == 100)
            dl_msg[0] = 0;
    }
}

/* Microsoft OAuth Device-Code background auth */
static pid_t auth_pid = -1;
static char  auth_code[24] = "";
static char  auth_uri[64]  = "";
static char  auth_msg[128] = "";
static bool  auth_err = false;

static void start_ms_login(void)
{
    if (auth_pid > 0)
        return;
    unlink("/tmp/mc-auth-status.txt");
    auth_code[0] = auth_uri[0] = 0;
    auth_err = false;
    snprintf(auth_msg, sizeof auth_msg, "Starting Microsoft OAuth sign-in...");
    pid_t pid = fork();
    if (pid == 0) {
        char *argv[] = {
            "/linux/bin/bash", "-c",
            "export LD_LIBRARY_PATH=/linux/usr/lib/jvm/java-21-openjdk-amd64/lib:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib/server:/linux/usr/lib/x86_64-linux-gnu; "
            "export JAVA_HOME=/linux/usr/lib/jvm/java-21-openjdk-amd64; "
            "exec /linux/usr/lib/jvm/java-21-openjdk-amd64/bin/java /linux/usr/share/monis/McAuth.java",
            NULL
        };
        execv(argv[0], argv);
        _exit(127);
    }
    auth_pid = pid;
}

static void poll_auth(void)
{
    if (auth_pid <= 0)
        return;
    FILE *f = fopen("/tmp/mc-auth-status.txt", "r");
    if (f) {
        char line[256];
        if (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (strncmp(line, "CODE|", 5) == 0) {
                char *p2 = strchr(line + 5, '|');
                if (p2) {
                    *p2 = 0;
                    snprintf(auth_code, sizeof auth_code, "%s", line + 5);
                    snprintf(auth_uri, sizeof auth_uri, "%s", p2 + 1);
                    snprintf(auth_msg, sizeof auth_msg, "Open %s and enter code: %s", auth_uri, auth_code);
                }
            } else if (strncmp(line, "POLL|", 5) == 0) {
                snprintf(auth_msg, sizeof auth_msg, "%s", line + 5);
            } else if (strncmp(line, "ERR|", 4) == 0) {
                auth_err = true;
                snprintf(auth_msg, sizeof auth_msg, "%s", line + 4);
            } else if (strncmp(line, "OK|", 3) == 0) {
                load_account_cfg();
                auth_code[0] = auth_msg[0] = 0;
            }
        }
        fclose(f);
    }
    int st = 0;
    if (waitpid(auth_pid, &st, WNOHANG) > 0) {
        auth_pid = -1;
        load_account_cfg();
    }
}

int main(int argc, char **argv)
{
    struct sysinfo si;
    memset(&si, 0, sizeof si);
    sysinfo(&si);
    uint64_t ram_mib = si.total_ram >> 20;
    int def_ram = ram_mib >= 8192 ? 3 : (ram_mib >= 3584 ? 2 : 1);
    load_launcher_cfg(def_ram);
    load_account_cfg();
    detect_nvidia_hw();

    if (argc > 1 && strcmp(argv[1], "--direct") == 0) {
        const char *u = (argc > 2 && argv[2][0]) ? argv[2] : cfg_user;
        return launch_minecraft(u, cfg_ram_gb, cfg_render_dist);
    }

    struct window w;
    if (win_open(&w, "Monis Minecraft 1.18 Launcher", 580, 560, ICON_TILES2048, 0) < 0)
        return launch_minecraft(cfg_user, cfg_ram_gb, cfg_render_dist);

    struct ui ui = { 0 };
    ui.win = &w;
    int want_play = 0;

    for (;;) {
        poll_download();
        poll_auth();
        int has_fabric = 0;
        const char *mc_root = find_mc_root(&has_fabric);
        bool ready = (mc_root != NULL && dl_pid <= 0);

        struct surface *s = &w.s;
        gfx_fill(s, 0, 0, s->w, s->h, THEME_BG_BASE);

        /* 1. Hero Header Card with Original Monis Cube Logo */
        struct rect hdr = { 20, 16, s->w - 40, 84 };
        gfx_rrect(s, hdr.x, hdr.y, hdr.w, hdr.h, 14, THEME_SURFACE_WINDOW, 255);
        gfx_rrect_outline(s, hdr.x, hdr.y, hdr.w, hdr.h, 14, THEME_LINE, 255);
        draw_monis_cube_logo(s, hdr.x + 16, hdr.y + 16);
        text_draw(s, hdr.x + 82, hdr.y + 16, &font_large, "Minecraft 1.18", THEME_TEXT_HI);
        text_draw(s, hdr.x + 82, hdr.y + 52, &font_ui,
                  nv_hw_ready ? (nv_gpu_label[0] ? nv_gpu_label : "NVIDIA Hardware Acceleration (GSP-RM)")
                              : (has_fabric ? "Monis Optimized  |  Java 21 + Fabric + Sodium"
                                            : "Monis Optimized  |  Java 21 + Mesa llvmpipe"),
                  nv_hw_ready ? THEME_OK : THEME_TEXT_DIM);
        const char *badge = ready ? "Ready" : (dl_pid > 0 ? "Downloading" : "Not Installed");
        uint32_t bcol = ready ? THEME_OK : THEME_ACCENT;
        int bw = text_width(&font_ui_bold, badge) + 22;
        struct rect br = { hdr.x + hdr.w - bw - 16, hdr.y + 18, bw, 26 };
        gfx_rrect(s, br.x, br.y, br.w, br.h, 13, bcol, 45);
        gfx_rrect_outline(s, br.x, br.y, br.w, br.h, 13, bcol, 220);
        text_draw_center(s, (struct rect){ br.x, br.y + (br.h - font_ui_bold.line_h) / 2, br.w, font_ui_bold.line_h },
                         &font_ui_bold, badge, bcol);

        /* 2. Microsoft Account Login Card */
        struct rect ac = { 20, 112, s->w - 40, 82 };
        gfx_rrect(s, ac.x, ac.y, ac.w, ac.h, 14, THEME_SURFACE_WINDOW, 255);
        gfx_rrect_outline(s, ac.x, ac.y, ac.w, ac.h, 14, THEME_LINE, 255);
        if (acc_signed_in) {
            text_draw(s, ac.x + 20, ac.y + 18, &font_ui_bold, acc_name, THEME_TEXT_HI);
            text_draw(s, ac.x + 20, ac.y + 42, &font_ui, "Verified Microsoft Account (Java Edition)", THEME_OK);
            struct rect sob = { ac.x + ac.w - 110, ac.y + 24, 92, 32 };
            if (ui_button(&ui, 150, sob, "Sign out", false)) {
                unlink(ACC_PATH);
                acc_signed_in = false;
                acc_name[0] = acc_uuid[0] = acc_token[0] = 0;
            }
        } else {
            text_draw(s, ac.x + 20, ac.y + 16, &font_ui_bold, "Microsoft Account", THEME_TEXT_HI);
            const char *asub = auth_msg[0] ? auth_msg : "Sign in to verify Minecraft Java Edition ownership";
            text_draw_fit(s, ac.x + 20, ac.y + 42, ac.w - 200, &font_ui, asub,
                          auth_err ? THEME_DANGER : (auth_code[0] ? THEME_ACCENT : THEME_TEXT_DIM));
            struct rect msb = { ac.x + ac.w - 176, ac.y + 24, 158, 34 };
            if (ui_button(&ui, 151, msb, auth_pid > 0 ? "Signing in..." : "Sign in with Microsoft", auth_pid <= 0) && auth_pid <= 0) {
                start_ms_login();
            }
        }

        /* 3. Settings Card: Offline/Dev Name, RAM, Render Distance, Performance Mode */
        struct rect sc = { 20, 206, s->w - 40, 248 };
        gfx_rrect(s, sc.x, sc.y, sc.w, sc.h, 14, THEME_SURFACE_WINDOW, 255);
        gfx_rrect_outline(s, sc.x, sc.y, sc.w, sc.h, 14, THEME_LINE, 255);

        text_draw(s, sc.x + 20, sc.y + 18, &font_ui_bold, "Offline / Dev name", THEME_TEXT_HI);
        text_draw(s, sc.x + 20, sc.y + 38, &font_ui, "Used only when not signed in", THEME_TEXT_DIM);
        struct rect tb = { sc.x + sc.w - 220, sc.y + 20, 200, 32 };
        ui_textbox(&ui, 100, tb, cfg_user, sizeof cfg_user, "MonisPlayer");

        gfx_fill(s, sc.x + 16, sc.y + 66, sc.w - 32, 1, THEME_LINE);
        text_draw(s, sc.x + 20, sc.y + 82, &font_ui_bold, "Memory (RAM)", THEME_TEXT_HI);
        text_draw(s, sc.x + 20, sc.y + 102, &font_ui, "Java heap allocation", THEME_TEXT_DIM);
        static const char *const ram_lbl[4] = { "1G", "2G", "3G", "4G" };
        for (int i = 0; i < 4; i++) {
            struct rect rb = { sc.x + sc.w - 220 + i * 52, sc.y + 84, 46, 30 };
            if (ui_button(&ui, 200 + i, rb, ram_lbl[i], cfg_ram_gb == i + 1)) {
                cfg_ram_gb = i + 1;
                save_launcher_cfg();
            }
        }

        gfx_fill(s, sc.x + 16, sc.y + 128, sc.w - 32, 1, THEME_LINE);
        char rd_sub[48];
        snprintf(rd_sub, sizeof rd_sub, "%d chunks (recommended: 5)", cfg_render_dist);
        text_draw(s, sc.x + 20, sc.y + 142, &font_ui_bold, "Render distance", THEME_TEXT_HI);
        text_draw(s, sc.x + 20, sc.y + 162, &font_ui, rd_sub, THEME_TEXT_DIM);
        float rdf = (float)(cfg_render_dist - 4) / 8.0f;
        struct rect rsl = { sc.x + sc.w - 220, sc.y + 152, 200, 20 };
        if (ui_slider(&ui, 300, rsl, &rdf, true)) {
            cfg_render_dist = 4 + (int)(rdf * 8.0f + 0.5f);
            save_launcher_cfg();
        }

        gfx_fill(s, sc.x + 16, sc.y + 188, sc.w - 32, 1, THEME_LINE);
        text_draw(s, sc.x + 20, sc.y + 200, &font_ui_bold, "Resolution", THEME_TEXT_HI);
        text_draw(s, sc.x + 20, sc.y + 220, &font_ui,
                  cfg_perf_mode == 0 ? "1920x1080 Native Full HD (NVIDIA HW Accel)"
                  : (cfg_perf_mode == 1 ? "1280x720 HD" : "960x540 + 2x fullscreen"),
                  THEME_TEXT_DIM);
        static const char *const perf_lbl[3] = { "1080p", "720p", "540p" };
        static const int perf_w[3] = { 66, 56, 56 };
        int px = sc.x + sc.w - 196;
        for (int i = 0; i < 3; i++) {
            struct rect pb_btn = { px, sc.y + 202, perf_w[i], 30 };
            if (ui_button(&ui, 350 + i, pb_btn, perf_lbl[i], cfg_perf_mode == i)) {
                cfg_perf_mode = i;
                save_launcher_cfg();
            }
            px += perf_w[i] + 6;
        }

        /* 4. Action Area: Progress bar or Primary Play / Download button */
        if (dl_pid > 0) {
            struct rect pb = { 20, 468, s->w - 40, 14 };
            gfx_rrect(s, pb.x, pb.y, pb.w, pb.h, 7, THEME_SURFACE_WINDOW, 255);
            int fw = dl_pct > 0 ? (pb.w * (dl_pct > 100 ? 100 : dl_pct)) / 100 : 0;
            if (fw > 0)
                gfx_rrect(s, pb.x, pb.y, fw, pb.h, 7, THEME_ACCENT, 255);
            text_draw_fit(s, 20, 488, s->w - 40, &font_ui, dl_msg, THEME_TEXT_HI);
        } else {
            struct rect act = { 20, 466, s->w - 40, 44 };
            if (ready) {
                if (ui_button(&ui, 400, act, "Play Minecraft 1.18", true)) {
                    save_launcher_cfg();
                    want_play = 1;
                    break;
                }
            } else {
                if (ui_button(&ui, 401, act, "Download Official Minecraft 1.18", true)) {
                    save_launcher_cfg();
                    start_download_118();
                }
            }
            if (dl_pct < 0 && dl_msg[0])
                text_draw_fit(s, 20, 514, s->w - 40, &font_ui, dl_msg, THEME_DANGER);
        }

        text_draw_center(s, (struct rect){ 16, s->h - 24, s->w - 32, font_ui.line_h }, &font_ui,
                         "Official 1.18 files downloaded from Mojang on demand. Not an official Minecraft product.",
                         THEME_TEXT_FAINT);

        ui_end(&ui);
        win_present(&w);

        struct win_event ev;
        int r = win_wait(&w, &ev, (dl_pid > 0 || auth_pid > 0) ? 250 : 1000);
        if (r < 0)
            break;
        if (r > 0) {
            if (ev.type == WEV_CLOSE || (ev.type == WEV_KEY && ev.key == 27 && dl_pid <= 0))
                break;
            ui_feed(&ui, &ev);
        }
    }

    win_close(&w);
    if (want_play)
        return launch_minecraft(cfg_user, cfg_ram_gb, cfg_render_dist);
    return 0;
}
