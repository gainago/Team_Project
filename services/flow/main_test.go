package main

import (
	"net/http/httptest"
	"strings"
	"testing"
)

func TestFlowHTTP(t *testing.T) {
	const body = `{"observed":15,"other":15,"cell":0,"overlap":0,"inferred":0,"detection":1,"hours":[15,null]}`
	handler := routes()
	for _, tc := range []struct {
		body   string
		status int
	}{
		{body, 200},
		{strings.Replace(body, "15", "7", 1), 422},
		{strings.Replace(body, "[15,null]", "[]", 1), 400},
		{strings.Replace(body, "[15,null]", "null", 1), 400},
		{strings.Replace(body, "0,", "null,", 1), 400},
		{strings.Replace(body, "cell", "entity_id", 1), 400},
		{body + body, 400},
		{strings.Repeat("x", 32769), 413},
	} {
		req := httptest.NewRequest("POST", "/v1/flow", strings.NewReader(tc.body))
		req.Header.Set("Content-Type", "application/json; charset=utf-8")
		w := httptest.NewRecorder()
		handler.ServeHTTP(w, req)
		if w.Code != tc.status {
			t.Fatalf("status %d instead of %d: %s", w.Code, tc.status, w.Body)
		}
		if tc.status == 200 && !strings.Contains(w.Body.String(), `"hours":[21,null]`) {
			t.Fatalf("unmasked result: %s", w.Body)
		}
	}
}
