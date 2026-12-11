package dev.rmx2111.bootswitch;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

/**
 * Root 执行 + shell 输出解析工具。
 *
 * <p>通过 {@code su -c} 调用部署在 {@code /data/local/boot-switch/boot-switch.sh} 的核心脚本，
 * 逐行回调给 UI，并解析 {@code status --kv} 的 {@code KEY=VALUE} 输出。
 */
public final class RootExec {
    /** 部署位置与 deploy-android.sh / boot-switch.sh 保持一致 */
    public static final String SCRIPT_PATH = "/data/local/boot-switch/boot-switch.sh";

    public interface LineListener {
        void onLine(String line);
    }

    public static final class Result {
        public final int exitCode;
        public final String output;

        public Result(int exitCode, String output) {
            this.exitCode = exitCode;
            this.output = output;
        }
    }

    private RootExec() {}

    public static Result runRoot(String shellCmd, LineListener listener) {
        StringBuilder sb = new StringBuilder();
        try {
            ProcessBuilder pb = new ProcessBuilder("su", "-c", shellCmd);
            pb.redirectErrorStream(true);
            Process p = pb.start();
            try (BufferedReader br = new BufferedReader(
                    new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = br.readLine()) != null) {
                    if (sb.length() > 0) sb.append('\n');
                    sb.append(line);
                    if (listener != null) {
                        listener.onLine(line);
                    }
                }
            }
            int code = p.waitFor();
            return new Result(code, sb.toString());
        } catch (Exception e) {
            String msg = "Exception: " + e.getMessage();
            if (listener != null) listener.onLine(msg);
            if (sb.length() > 0) sb.append('\n');
            sb.append(msg);
            return new Result(-1, sb.toString());
        }
    }

    public static Result runScript(String args, LineListener listener) {
        return runRoot("/system/bin/sh " + SCRIPT_PATH + " " + args, listener);
    }

    public static Map<String, String> parseKeyValues(String output) {
        Map<String, String> map = new HashMap<>();
        if (output == null) return map;
        for (String line : output.split("\n")) {
            int eq = line.indexOf('=');
            if (eq > 0) {
                String k = line.substring(0, eq).trim();
                String v = line.substring(eq + 1).trim();
                map.put(k, v);
            }
        }
        return map;
    }

    public static String shortSha(String sha) {
        if (sha == null || sha.isEmpty()) return "-";
        return sha.length() > 16 ? sha.substring(0, 16) + "…" : sha;
    }
}