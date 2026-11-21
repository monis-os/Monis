/* user/bin/minecraft.c - Monis launcher for Minecraft Java 1.18 (Fabric + Sodium + Mesa llvmpipe / OpenJDK 21). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <monis.h>

static char cp_buf[65536];

static void ensure_default_options(int chunk_threads)
{
    struct stat st;
    if (stat("/home/minecraft/options.txt", &st) != 0) {
        FILE *f = fopen("/home/minecraft/options.txt", "w");
        if (f) {
            fputs(
                "version:2860\n"
                "autoJump:true\n"
                "enableVsync:false\n"
                "entityShadows:false\n"
                "fullscreen:false\n"
                "graphicsMode:0\n"
                "ao:0\n"
                "biomeBlendRadius:0\n"
                "renderClouds:false\n"
                "renderDistance:6\n"
                "simulationDistance:6\n"
                "entityDistanceScaling:0.75\n"
                "maxFps:60\n"
                "mipmapLevels:0\n"
                "particles:2\n"
                "overrideWidth:1280\n"
                "overrideHeight:720\n"
                "guiScale:2\n"
                "narrator:0\n"
                "skipMultiplayerWarning:true\n"
                "tutorialStep:none\n",
                f);
            fclose(f);
        }
    }
    if (stat("/home/minecraft/config/sodium-options.json", &st) != 0) {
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
                "    \"use_advanced_staging_buffers\": true,\n"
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
                chunk_threads);
            fclose(sf);
        }
    }
}

int main(int argc, char **argv)
{
    const char *user = (argc > 1 && argv[1][0]) ? argv[1] : "MonisPlayer";
    struct sysinfo si;
    memset(&si, 0, sizeof si);
    sysinfo(&si);
    int ncpu = si.ncpus > 0 ? (int)si.ncpus : 4;
    int lp_threads = ncpu >= 8 ? ncpu / 2 : (ncpu > 2 ? ncpu - 1 : 2);
    int chunk_threads = ncpu >= 8 ? 3 : 2;
    uint64_t ram_mib = si.total_ram >> 20;
    const char *xmx = ram_mib >= 8192 ? "3G" : (ram_mib >= 3584 ? "2G" : "1G");

    mkdir("/home/minecraft", 0755);
    mkdir("/home/minecraft/logs", 0755);
    mkdir("/home/minecraft/config", 0755);
    mkdir("/home/minecraft/mods", 0755);
    mkdir("/home/logs", 0755);
    mkdir("/tmp/xdg", 0755);
    ensure_default_options(chunk_threads);

    int use_fabric = 1;
    FILE *f = fopen("/linux/opt/minecraft/fabric_classpath.txt", "r");
    if (!f) {
        use_fabric = 0;
        f = fopen("/linux/opt/minecraft/classpath.txt", "r");
    }
    if (!f) {
        fprintf(stderr, "minecraft: /linux/opt/minecraft/classpath.txt not found (is USB payload mounted?)\n");
        return 1;
    }
    size_t n = fread(cp_buf, 1, sizeof(cp_buf) - 1, f);
    fclose(f);
    cp_buf[n] = '\0';
    cp_buf[strcspn(cp_buf, "\r\n")] = '\0';

    /* Java 21 @argfile avoids execve per-argument length limits for long -cp */
    FILE *af = fopen("/tmp/mc.args", "w");
    if (!af) {
        perror("minecraft: /tmp/mc.args");
        return 1;
    }
    fprintf(af, "-cp\n%s\n", cp_buf);
    fclose(af);

    FILE *cf = fopen("/tmp/.XCompose", "w");
    if (cf) {
        fputs("<Multi_key> <space> <space> : \" \" nobreakspace\n", cf);
        fclose(cf);
    }

    FILE *sf = fopen("/tmp/mc.sh", "w");
    if (!sf) {
        perror("minecraft: /tmp/mc.sh");
        return 1;
    }
    fprintf(sf,
        "#!/linux/bin/bash\n"
        "cd /home/minecraft\n"
        "/linux/bin/busybox mkdir -p /home/minecraft/.fabric /home/minecraft/logs /home/minecraft/config /home/minecraft/.mesa_cache /tmp/mc-glfw\n"
        "/linux/bin/busybox ln -sf /linux/opt/minecraft/natives/libglfw_wayland.so /tmp/mc-glfw/libglfw.so.3\n"
        "if [ -d /linux/opt/minecraft/fabric_cache/remappedJars ] && [ ! -e /home/minecraft/.fabric/remappedJars ]; then\n"
        "  /linux/bin/busybox ln -s /linux/opt/minecraft/fabric_cache/remappedJars /home/minecraft/.fabric/remappedJars\n"
        "fi\n"
        "if [ -d /linux/opt/minecraft/fabric_cache/processedMods ] && [ ! -e /home/minecraft/.fabric/processedMods ]; then\n"
        "  /linux/bin/busybox ln -s /linux/opt/minecraft/fabric_cache/processedMods /home/minecraft/.fabric/processedMods\n"
        "fi\n"
        "export LD_LIBRARY_PATH=/tmp/mc-glfw:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib:/linux/usr/lib/jvm/java-21-openjdk-amd64/lib/server:/linux/usr/lib/x86_64-linux-gnu:/linux/opt/minecraft/natives\n"
        "export JAVA_HOME=/linux/usr/lib/jvm/java-21-openjdk-amd64\n"
        "export XDG_RUNTIME_DIR=/tmp/xdg\n"
        "export WAYLAND_DISPLAY=wayland-0\n"
        "export XCOMPOSEFILE=/tmp/.XCompose\n"
        "export EGL_PLATFORM=wayland\n"
        "export LIBGL_ALWAYS_SOFTWARE=1\n"
        "export GALLIUM_DRIVER=llvmpipe\n"
        "export LP_NUM_THREADS=%d\n"
        "export LIBGL_DRIVERS_PATH=/linux/usr/lib/x86_64-linux-gnu/dri\n"
        "export __EGL_VENDOR_LIBRARY_FILENAMES=/linux/usr/share/glvnd/egl_vendor.d/50_mesa.json\n"
        "export MESA_GL_VERSION_OVERRIDE=4.5\n"
        "export MESA_GLSL_VERSION_OVERRIDE=450\n"
        "export MESA_NO_ERROR=1\n"
        "export MESA_SHADER_CACHE_DIR=/home/minecraft/.mesa_cache\n"
        "export ALSOFT_DRIVERS=alsa\n"
        "export HOME=/home\n"
        "export PATH=/linux/usr/bin:/linux/bin:/bin\n"
        "echo '=== Monis Minecraft 1.18 (%s, LP_NUM_THREADS=%d, CPUs=%d, Xmx=%s) ==='\n"
        "exec /linux/usr/lib/jvm/java-21-openjdk-amd64/bin/java \\\n"
        "  -Xmx%s -Xms512M \\\n"
        "  -XX:+ErrorFileToStderr \\\n"
        "  -XX:+UseG1GC -XX:MaxGCPauseMillis=20 -XX:+UnlockExperimentalVMOptions -XX:G1NewSizePercent=20 -XX:G1ReservePercent=20 \\\n"
        "  -Djava.library.path=/linux/opt/minecraft/natives \\\n"
        "  -Dorg.lwjgl.librarypath=/linux/opt/minecraft/natives \\\n"
        "  -Dorg.lwjgl.glfw.libname=/linux/usr/lib/x86_64-linux-gnu/libglfw_monis.so \\\n"
        "  -Dorg.lwjgl.openal.libname=/linux/usr/lib/x86_64-linux-gnu/libopenal.so.1 \\\n"
        "  -Dorg.lwjgl.opengl.libname=/linux/usr/lib/x86_64-linux-gnu/libGL.so.1 \\\n"
        "  -Dorg.lwjgl.util.NoChecks=true \\\n"
        "  -Dminecraft.api.auth.host=http://127.0.0.1:1 \\\n"
        "  -Dminecraft.api.account.host=http://127.0.0.1:1 \\\n"
        "  -Dminecraft.api.session.host=http://127.0.0.1:1 \\\n"
        "  -Dminecraft.api.services.host=http://127.0.0.1:1 \\\n"
        "%s"
        "  @/tmp/mc.args \\\n"
        "  %s \\\n"
        "  --version 1.18 \\\n"
        "  --gameDir /home/minecraft \\\n"
        "  --assetsDir /linux/opt/minecraft/assets \\\n"
        "  --assetIndex 1.18 \\\n"
        "  --username '%s' \\\n"
        "  --accessToken 0 \\\n"
        "  --userType legacy\n",
        lp_threads,
        use_fabric ? "Fabric+Sodium" : "Vanilla",
        lp_threads, ncpu, xmx, xmx,
        use_fabric ?
            "  -Dfabric.gameJarPath=/linux/opt/minecraft/versions/1.18/1.18.jar \\\n"
            "  -Dfabric.addMods=/linux/opt/minecraft/mods \\\n"
            "  -Dfabric.skipMcProvider=false \\\n" : "",
        use_fabric ? "net.fabricmc.loader.impl.launch.knot.KnotClient" : "net.minecraft.client.main.Main",
        user);
    fclose(sf);

    char *bargv[] = { "/linux/bin/bash", "/tmp/mc.sh", NULL };
    execv("/linux/bin/bash", bargv);
    perror("minecraft: execv /linux/bin/bash");
    return 127;
}
