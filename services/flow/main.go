// Service used only by the C++ backend on the private Compose network.
package main

import (
	"bytes"
	"encoding/json"
	"io"
	"log"
	"mime"
	"net/http"
	"os"
	"time"

	"trassa/flow/estimate"
)

type request struct {
	estimate.Counts
	Hours []*int64 `json:"hours"`
}

func handleFlow(w http.ResponseWriter, r *http.Request) {
	kind, _, _ := mime.ParseMediaType(r.Header.Get("Content-Type"))
	if kind != "application/json" {
		http.Error(w, "JSON required", http.StatusUnsupportedMediaType)
		return
	}
	body, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 32<<10))
	if err != nil {
		http.Error(w, "body too large or incomplete", http.StatusRequestEntityTooLarge)
		return
	}
	// A missing numeric field is not a zero observation. Older gateways
	// must not silently turn into valid requests for another schema.
	var keys map[string]json.RawMessage
	required := []string{"observed", "cell", "other", "overlap", "inferred", "detection", "hours"}
	if json.Unmarshal(body, &keys) != nil || len(keys) != len(required) {
		http.Error(w, "invalid fields", http.StatusBadRequest)
		return
	}
	for _, k := range required {
		if raw, ok := keys[k]; !ok || bytes.Equal(raw, []byte("null")) {
			http.Error(w, "missing "+k, http.StatusBadRequest)
			return
		}
	}
	var q request
	// A seven-day interval that starts between hour boundaries spans 169 buckets.
	if json.Unmarshal(body, &q) != nil || len(q.Hours) < 1 || len(q.Hours) > 169 {
		http.Error(w, "invalid flow input", http.StatusBadRequest)
		return
	}
	result, err := estimate.Population(q.Counts, q.Hours)
	if err != nil {
		http.Error(w, err.Error(), http.StatusUnprocessableEntity)
		return
	}
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	json.NewEncoder(w).Encode(result)
}

func routes() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /health", func(w http.ResponseWriter, _ *http.Request) { w.WriteHeader(http.StatusNoContent) })
	mux.HandleFunc("POST /v1/flow", handleFlow)
	return mux
}

func main() {
	if len(os.Args) == 2 && os.Args[1] == "-health" {
		c := http.Client{Timeout: 2 * time.Second}
		resp, err := c.Get("http://127.0.0.1:8081/health")
		if err != nil || resp.StatusCode != 204 {
			os.Exit(1)
		}
		resp.Body.Close()
		return
	}
	s := http.Server{Addr: ":8081", Handler: routes(), ReadTimeout: 5 * time.Second,
		WriteTimeout: 5 * time.Second, IdleTimeout: 30 * time.Second, MaxHeaderBytes: 8192}
	log.Fatal(s.ListenAndServe())
}
