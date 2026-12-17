package trassa;

import com.google.gson.*;
import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;
import java.io.IOException;
import java.net.HttpURLConnection;
import java.net.InetSocketAddress;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.util.Set;
import java.util.concurrent.*;
import scala.Option;

public final class Quality {
    private static final Gson JSON = new GsonBuilder().setStrictness(Strictness.STRICT)
        .serializeNulls().create();
    private static final int LIMIT = 32 * 1024;

    private static void require(boolean valid) {
        if (!valid) throw new IllegalArgumentException("Invalid quality input");
    }

    private static JsonObject fields(JsonElement value, String... names) {
        require(value != null && value.isJsonObject());
        var obj = value.getAsJsonObject();
        require(obj.keySet().equals(Set.of(names)));
        return obj;
    }

    private static JsonArray array(JsonElement value, int limit) {
        require(value.isJsonArray() && value.getAsJsonArray().size() <= limit);
        return value.getAsJsonArray();
    }

    private static double distance(JsonElement value) {
        require(value.isJsonPrimitive() && value.getAsJsonPrimitive().isNumber());
        double d = value.getAsDouble();
        require(d >= 0 && d <= 1e15);
        return d;
    }

    private static long count(JsonElement value) {
        require(value.isJsonPrimitive() && value.getAsJsonPrimitive().isNumber());
        long n = Long.parseLong(value.getAsString());
        require(n >= 0);
        return n;
    }

    private static Double nullable(Option<?> number) {
        return number.isDefined() ? (Double) number.get() : null;
    }

    static JsonObject calculate(String input) {
        var request = fields(JSON.fromJson(input, JsonElement.class), "matched_m", "total_m",
            "correct", "linked", "position_errors_m", "windows");
        double matched = distance(request.get("matched_m")), total = distance(request.get("total_m"));
        long correct = count(request.get("correct")), linked = count(request.get("linked"));
        require(matched <= total && correct <= linked);

        // At most four evaluation days, with 24 routes and 3 areas x 3 hours per day.
        var points = array(request.get("position_errors_m"), 4 * 24);
        var distances = new double[points.size()];
        for (int i = 0; i < distances.length; ++i) distances[i] = distance(points.get(i));

        var rows = array(request.get("windows"), 4 * 3 * 3);
        var windows = new Window[rows.size()];
        for (int i = 0; i < windows.length; ++i) {
            var row = fields(rows.get(i), "truth", "estimate", "ci90");
            var ci = array(row.get("ci90"), 2);
            require(ci.size() == 2);
            long low = count(ci.get(0)), high = count(ci.get(1)), estimate = count(row.get("estimate"));
            require(low <= estimate && estimate <= high);
            windows[i] = new Window(count(row.get("truth")), estimate, low, high);
        }

        Score score = Metrics.score(matched, total, correct, linked, distances, windows);
        JsonObject metrics = new JsonObject();
        metrics.addProperty("route_edge_recall", nullable(score.recall()));
        metrics.addProperty("identity_precision", nullable(score.precision()));
        metrics.addProperty("position_mean_m", nullable(score.mean()));
        metrics.addProperty("position_median_m", nullable(score.median()));
        metrics.addProperty("flow_mape", nullable(score.mape()));
        metrics.addProperty("ci90_coverage", nullable(score.coverage()));
        JsonArray scores = new JsonArray();
        for (Comparison comparison : score.comparisons()) {
            JsonObject row = new JsonObject();
            row.addProperty("error", nullable(comparison.error()));
            row.addProperty("covered", comparison.covered());
            scores.add(row);
        }
        JsonObject result = new JsonObject();
        result.add("metrics", metrics);
        result.addProperty("flow_samples", score.sampleCount());
        result.add("scores", scores);
        return result;
    }

    private static void handle(HttpExchange exchange) throws IOException {
        try (exchange) {
            if (!exchange.getRequestURI().getPath().equals(exchange.getHttpContext().getPath())) {
                exchange.sendResponseHeaders(404, -1);
                return;
            }
            if (!"POST".equals(exchange.getRequestMethod())) {
                exchange.sendResponseHeaders(405, -1);
                return;
            }
            String type = exchange.getRequestHeaders().getFirst("Content-Type");
            if (type == null || !type.split(";", 2)[0].trim().equalsIgnoreCase("application/json")) {
                exchange.sendResponseHeaders(415, -1);
                return;
            }
            byte[] body = exchange.getRequestBody().readNBytes(LIMIT + 1);
            if (body.length > LIMIT) {
                exchange.sendResponseHeaders(413, -1);
                return;
            }
            byte[] response;
            try {
                var result = calculate(new String(body, StandardCharsets.UTF_8));
                response = JSON.toJson(result).getBytes(StandardCharsets.UTF_8);
            } catch (IllegalArgumentException | JsonParseException invalid) {
                exchange.sendResponseHeaders(400, -1);
                return;
            }
            exchange.getResponseHeaders().set("Content-Type", "application/json");
            exchange.getResponseHeaders().set("Cache-Control", "no-store");
            exchange.sendResponseHeaders(200, response.length);
            exchange.getResponseBody().write(response);
        }
    }

    public static void main(String[] args) throws IOException {
        if (args.length == 1 && args[0].equals("--health")) {
            var conn = (HttpURLConnection) URI.create("http://127.0.0.1:8082/health").toURL().openConnection();
            conn.setConnectTimeout(1000);
            conn.setReadTimeout(1000);
            if (conn.getResponseCode() != 204) System.exit(1);
            return;
        }
        HttpServer server = HttpServer.create(new InetSocketAddress(8082), 32);
        server.setExecutor(new ThreadPoolExecutor(2, 4, 30, TimeUnit.SECONDS,
            new ArrayBlockingQueue<>(32), new ThreadPoolExecutor.CallerRunsPolicy()));
        server.createContext("/health", ex -> {
            try (ex) { ex.sendResponseHeaders(204, -1); }
        });
        server.createContext("/v1/quality", Quality::handle);
        server.start();
    }
}
