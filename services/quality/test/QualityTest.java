package trassa;

import com.google.gson.JsonParseException;

public class QualityTest {
    private static void reject(String body) {
        try {
            Quality.calculate(body);
            throw new AssertionError("Invalid input accepted");
        } catch (IllegalArgumentException | JsonParseException expected) {
            // Expected validation failure.
        }
    }

    public static void main(String[] args) {
        String body = """
            {"matched_m":2.5,"total_m":5,"correct":0,"linked":0,"position_errors_m":[],
             "windows":[{"truth":4,"estimate":6,"ci90":[4,8]}]}
            """;
        var result = Quality.calculate(body);
        var metrics = result.getAsJsonObject("metrics");
        assert metrics.size() == 6 && metrics.get("route_edge_recall").getAsDouble() == 0.5;
        assert metrics.get("identity_precision").isJsonNull() && metrics.get("position_mean_m").isJsonNull();
        assert result.getAsJsonArray("scores").get(0).getAsJsonObject().get("covered").getAsBoolean();
        reject("{}");
        reject(body + "{}");
        reject(body.replace("2.5", "5.1"));
        reject(body.replace("2.5", "1e600"));
        reject(body.replace(":0,", ":1,").replace("\"linked\":1", "\"linked\":0"));
        reject(body.replace("4,8", "7,8"));
        reject(body.replace("4,8", "4"));
        reject(body.replace("[]", "[-1]"));
        reject(body.replace("[]", "[" + "1,".repeat(96) + "0]"));
        reject(body.replace("4,8", "4.1,8"));
        reject(body.replace("\"truth\"", "\"id\":1,\"truth\""));
        reject(body.replace("2.5", "\"2.5\""));
        System.out.println("Java quality validation passed");
    }
}
