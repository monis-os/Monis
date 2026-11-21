import java.io.*;
import java.net.URI;
import java.net.http.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.KeyStore;
import java.security.cert.*;
import java.time.Duration;
import java.util.*;
import java.util.regex.*;
import javax.net.ssl.*;

/**
 * Official Mojang Minecraft 1.18-only on-demand downloader for Monis OS.
 * Downloads ONLY version 1.18 directly from official Mojang/Minecraft servers
 * so public Monis beta images never redistribute copyrighted Mojang files.
 */
public class McDownload118 {
    private static final String MANIFEST_URL =
        "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json";
    private static final Path STATUS_FILE = Path.of("/tmp/mc-dl-status.txt");
    private static final HttpClient HTTP = buildClient();

    private static HttpClient buildClient() {
        HttpClient.Builder b = HttpClient.newBuilder()
            .connectTimeout(Duration.ofSeconds(15))
            .followRedirects(HttpClient.Redirect.NORMAL);
        for (String p : new String[]{ "/linux/etc/ssl/certs/ca-certificates.crt", "/etc/ssl/certs/ca-certificates.crt" }) {
            Path cp = Path.of(p);
            if (Files.isReadable(cp)) {
                try (InputStream in = Files.newInputStream(cp)) {
                    KeyStore ks = KeyStore.getInstance(KeyStore.getDefaultType());
                    ks.load(null, null);
                    CertificateFactory cf = CertificateFactory.getInstance("X.509");
                    int idx = 0;
                    for (Certificate c : cf.generateCertificates(in))
                        ks.setCertificateEntry("ca" + (idx++), c);
                    TrustManagerFactory tmf = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
                    tmf.init(ks);
                    SSLContext sc = SSLContext.getInstance("TLS");
                    sc.init(null, tmf.getTrustManagers(), null);
                    b.sslContext(sc);
                    break;
                } catch (Exception ignored) {}
            }
        }
        return b.build();
    }

    private static void status(int pct, String msg) {
        try {
            Files.writeString(STATUS_FILE, pct + "|" + msg + "\n", StandardCharsets.UTF_8);
        } catch (IOException ignored) {}
        System.out.println("[" + pct + "%] " + msg);
    }

    private static String fetchString(String url) throws Exception {
        HttpRequest req = HttpRequest.newBuilder(URI.create(url))
            .timeout(Duration.ofSeconds(30)).GET().build();
        HttpResponse<String> resp = HTTP.send(req, HttpResponse.BodyHandlers.ofString());
        if (resp.statusCode() != 200)
            throw new IOException("HTTP " + resp.statusCode() + " for " + url);
        return resp.body();
    }

    private static void downloadFile(String url, Path dst) throws Exception {
        if (Files.exists(dst) && Files.size(dst) > 0)
            return;
        Files.createDirectories(dst.getParent());
        HttpRequest req = HttpRequest.newBuilder(URI.create(url))
            .timeout(Duration.ofSeconds(60)).GET().build();
        HttpResponse<Path> resp = HTTP.send(req, HttpResponse.BodyHandlers.ofFile(dst));
        if (resp.statusCode() != 200) {
            Files.deleteIfExists(dst);
            throw new IOException("HTTP " + resp.statusCode() + " for " + url);
        }
    }

    public static void main(String[] args) {
        Path root = Path.of(args.length > 0 ? args[0] : "/tmp/mc-118");
        try {
            status(2, "Fetching Mojang 1.18 manifest...");
            String manifest = fetchString(MANIFEST_URL);

            Matcher mVer = Pattern.compile("\"id\"\\s*:\\s*\"1\\.18\"[^}]*?\"url\"\\s*:\\s*\"([^\"]+)\"")
                .matcher(manifest);
            if (!mVer.find())
                throw new IOException("Version 1.18 not found in Mojang manifest");
            String verUrl = mVer.group(1);

            status(6, "Fetching 1.18 version metadata...");
            String verJson = fetchString(verUrl);

            // 1. Download official 1.18 client.jar
            Matcher mClient = Pattern.compile("\"client\"\\s*:\\s*\\{[^}]*?\"url\"\\s*:\\s*\"([^\"]+)\"")
                .matcher(verJson);
            if (!mClient.find())
                throw new IOException("client.jar URL not found");
            Path clientJar = root.resolve("versions/1.18/1.18.jar");
            status(12, "Downloading Minecraft 1.18 client.jar...");
            downloadFile(mClient.group(1), clientJar);

            // 2. Download required libraries (non-native x86_64/pure-Java JARs)
            List<String> cpEntries = new ArrayList<>();
            Matcher mLib = Pattern.compile(
                "\"artifact\"\\s*:\\s*\\{[^}]*?\"path\"\\s*:\\s*\"([^\"]+)\"[^}]*?\"url\"\\s*:\\s*\"([^\"]+)\"")
                .matcher(verJson);
            List<String[]> libs = new ArrayList<>();
            while (mLib.find()) {
                String path = mLib.group(1);
                String url = mLib.group(2);
                if (path.contains("natives-windows") || path.contains("natives-macos") || path.contains("natives-osx"))
                    continue;
                libs.add(new String[]{ path, url });
            }
            for (int i = 0; i < libs.size(); i++) {
                int pct = 20 + (i * 45) / Math.max(1, libs.size());
                String path = libs.get(i)[0];
                Path dst = root.resolve("libraries").resolve(path);
                if (i % 4 == 0)
                    status(pct, "Downloading libraries (" + (i + 1) + "/" + libs.size() + ")...");
                downloadFile(libs.get(i)[1], dst);
                cpEntries.add(dst.toString());
            }
            cpEntries.add(clientJar.toString());
            Files.writeString(root.resolve("classpath.txt"), String.join(":", cpEntries) + "\n", StandardCharsets.UTF_8);

            // 3. Download asset index 1.18.json + core asset objects
            Matcher mIdx = Pattern.compile("\"assetIndex\"\\s*:\\s*\\{[^}]*?\"url\"\\s*:\\s*\"([^\"]+)\"")
                .matcher(verJson);
            if (mIdx.find()) {
                status(68, "Downloading 1.18 asset index...");
                String idxJson = fetchString(mIdx.group(1));
                Path idxFile = root.resolve("assets/indexes/1.18.json");
                Files.createDirectories(idxFile.getParent());
                Files.writeString(idxFile, idxJson, StandardCharsets.UTF_8);

                Matcher mObj = Pattern.compile("\"hash\"\\s*:\\s*\"([0-9a-f]{40})\"").matcher(idxJson);
                LinkedHashSet<String> hashes = new LinkedHashSet<>();
                while (mObj.find()) hashes.add(mObj.group(1));
                int done = 0, total = hashes.size();
                for (String h : hashes) {
                    String prefix = h.substring(0, 2);
                    Path dst = root.resolve("assets/objects").resolve(prefix).resolve(h);
                    if (!Files.exists(dst)) {
                        try {
                            downloadFile("https://resources.download.minecraft.net/" + prefix + "/" + h, dst);
                        } catch (Exception ignored) {}
                    }
                    done++;
                    if (done % 25 == 0 || done == total) {
                        int pct = 70 + (done * 29) / Math.max(1, total);
                        status(pct, "Downloading 1.18 assets (" + done + "/" + total + ")...");
                    }
                }
            }
            status(100, "DONE");
        } catch (Exception e) {
            status(-1, "Error: " + e.getMessage());
            System.exit(1);
        }
    }
}
