import java.io.*;
import java.net.URI;
import java.net.URLEncoder;
import java.net.http.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.security.KeyStore;
import java.security.cert.*;
import java.time.Duration;
import java.util.regex.*;
import javax.net.ssl.*;

/**
 * Real Microsoft OAuth 2.0 Device-Code -> Xbox Live -> XSTS -> Minecraft Services
 * authenticator for Monis Minecraft 1.18 Launcher.
 *
 * Writes live UI state to /tmp/mc-auth-status.txt:
 *   CODE|<user_code>|<verification_uri>
 *   POLL|<message>
 *   OK|<username>|<uuid>|<mc_access_token>
 *   ERR|<message>
 */
public class McAuth {
    private static final Path STATUS = Path.of("/tmp/mc-auth-status.txt");
    private static final Path ACCOUNT = Path.of("/home/minecraft/account.cfg");
    private static final HttpClient HTTP = buildClient();

    private static HttpClient buildClient() {
        HttpClient.Builder b = HttpClient.newBuilder().connectTimeout(Duration.ofSeconds(15));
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

    private static void writeStatus(String line) {
        try {
            Files.writeString(STATUS, line + "\n", StandardCharsets.UTF_8);
        } catch (IOException ignored) {}
        System.out.println(line);
    }

    private static String jsonStr(String json, String key) {
        Matcher m = Pattern.compile("\"" + Pattern.quote(key) + "\"\\s*:\\s*\"([^\"]+)\"").matcher(json);
        return m.find() ? m.group(1) : null;
    }

    private static int jsonInt(String json, String key, int def) {
        Matcher m = Pattern.compile("\"" + Pattern.quote(key) + "\"\\s*:\\s*(\\d+)").matcher(json);
        return m.find() ? Integer.parseInt(m.group(1)) : def;
    }

    private static String postForm(String url, String body) throws Exception {
        HttpRequest req = HttpRequest.newBuilder(URI.create(url))
            .timeout(Duration.ofSeconds(20))
            .header("Content-Type", "application/x-www-form-urlencoded")
            .POST(HttpRequest.BodyPublishers.ofString(body))
            .build();
        return HTTP.send(req, HttpResponse.BodyHandlers.ofString()).body();
    }

    private static String postJson(String url, String json) throws Exception {
        HttpRequest req = HttpRequest.newBuilder(URI.create(url))
            .timeout(Duration.ofSeconds(20))
            .header("Content-Type", "application/json")
            .header("Accept", "application/json")
            .POST(HttpRequest.BodyPublishers.ofString(json))
            .build();
        HttpResponse<String> r = HTTP.send(req, HttpResponse.BodyHandlers.ofString());
        if (r.statusCode() < 200 || r.statusCode() >= 300)
            throw new IOException("HTTP " + r.statusCode() + " from " + url);
        return r.body();
    }

    public static void main(String[] args) {
        try {
            String clientId = System.getenv("MONIS_MS_CLIENT_ID");
            Path cidFile = Path.of("/home/minecraft/ms_client_id.txt");
            if ((clientId == null || clientId.isBlank()) && Files.exists(cidFile))
                clientId = Files.readString(cidFile, StandardCharsets.UTF_8).trim();
            if (clientId == null || clientId.isBlank()) {
                writeStatus("ERR|Set Azure Client ID in /home/minecraft/ms_client_id.txt to enable Microsoft login");
                System.exit(1);
            }

            // 1. Request Microsoft OAuth2 Device Code
            writeStatus("POLL|Contacting Microsoft login servers...");
            String dcResp = postForm(
                "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode",
                "client_id=" + URLEncoder.encode(clientId, StandardCharsets.UTF_8) +
                "&scope=" + URLEncoder.encode("XboxLive.signin offline_access", StandardCharsets.UTF_8));
            String userCode = jsonStr(dcResp, "user_code");
            String devCode  = jsonStr(dcResp, "device_code");
            String verUri   = jsonStr(dcResp, "verification_uri");
            int interval    = Math.max(5, jsonInt(dcResp, "interval", 5));
            if (userCode == null || devCode == null)
                throw new IOException("Microsoft device code request failed");
            if (verUri == null) verUri = "https://microsoft.com/link";

            writeStatus("CODE|" + userCode + "|" + verUri);

            // 2. Poll token endpoint until user completes login in browser/phone
            String msToken = null;
            for (int i = 0; i < 120; i++) {
                Thread.sleep(interval * 1000L);
                String tokResp = postForm(
                    "https://login.microsoftonline.com/consumers/oauth2/v2.0/token",
                    "grant_type=urn:ietf:params:oauth:grant-type:device_code" +
                    "&client_id=" + URLEncoder.encode(clientId, StandardCharsets.UTF_8) +
                    "&device_code=" + URLEncoder.encode(devCode, StandardCharsets.UTF_8));
                msToken = jsonStr(tokResp, "access_token");
                if (msToken != null)
                    break;
                String err = jsonStr(tokResp, "error");
                if (err != null && !err.equals("authorization_pending") && !err.equals("slow_down"))
                    throw new IOException("Microsoft login error: " + err);
            }
            if (msToken == null)
                throw new IOException("Login timed out");

            // 3. Authenticate with Xbox Live
            writeStatus("POLL|Authenticating with Xbox Live...");
            String xblResp = postJson(
                "https://user.auth.xboxlive.com/user/authenticate",
                "{\"Properties\":{\"AuthMethod\":\"RPS\",\"SiteName\":\"user.auth.xboxlive.com\"," +
                "\"RpsTicket\":\"d=" + msToken + "\"},\"RelyingParty\":\"http://auth.xboxlive.com\",\"TokenType\":\"JWT\"}");
            String xblToken = jsonStr(xblResp, "Token");
            String uhs = jsonStr(xblResp, "uhs");
            if (xblToken == null || uhs == null)
                throw new IOException("Xbox Live auth failed");

            // 4. Obtain XSTS token for Minecraft Services
            writeStatus("POLL|Verifying Xbox XSTS token...");
            String xstsResp = postJson(
                "https://xsts.auth.xboxlive.com/xsts/authorize",
                "{\"Properties\":{\"SandboxId\":\"RETAIL\",\"UserTokens\":[\"" + xblToken + "\"]}," +
                "\"RelyingParty\":\"rp://api.minecraftservices.com/\",\"TokenType\":\"JWT\"}");
            String xstsToken = jsonStr(xstsResp, "Token");
            if (xstsToken == null)
                throw new IOException("XSTS authorization failed");

            // 5. Login to Minecraft Services
            writeStatus("POLL|Signing in to Minecraft Services...");
            String mcResp = postJson(
                "https://api.minecraftservices.com/authentication/login_with_xbox",
                "{\"identityToken\":\"XBL3.0 x=" + uhs + ";" + xstsToken + "\"}");
            String mcToken = jsonStr(mcResp, "access_token");
            if (mcToken == null)
                throw new IOException("Minecraft authentication failed");

            // 6. Verify Minecraft profile ownership
            writeStatus("POLL|Checking Minecraft Java profile...");
            HttpRequest profReq = HttpRequest.newBuilder(URI.create("https://api.minecraftservices.com/minecraft/profile"))
                .timeout(Duration.ofSeconds(20))
                .header("Authorization", "Bearer " + mcToken)
                .GET().build();
            HttpResponse<String> profResp = HTTP.send(profReq, HttpResponse.BodyHandlers.ofString());
            if (profResp.statusCode() != 200)
                throw new IOException("This Microsoft account does not own Minecraft Java Edition");
            String uuid = jsonStr(profResp.body(), "id");
            String name = jsonStr(profResp.body(), "name");
            if (uuid == null || name == null)
                throw new IOException("Invalid Minecraft profile response");

            Files.createDirectories(ACCOUNT.getParent());
            Files.writeString(ACCOUNT,
                "name=" + name + "\nuuid=" + uuid + "\ntoken=" + mcToken + "\n",
                StandardCharsets.UTF_8);
            writeStatus("OK|" + name + "|" + uuid + "|" + mcToken);
        } catch (Exception e) {
            writeStatus("ERR|" + e.getMessage());
            System.exit(1);
        }
    }
}
