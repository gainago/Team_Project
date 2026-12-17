package estimate

import "testing"

func TestChapmanAndMask(t *testing.T) {
	n := int64(20)
	r, err := Population(Counts{Observed: 69, Other: 49, Cell: 39, Overlap: 19, Inferred: 2}, []*int64{&n, nil})
	if err != nil || r.Method != "chapman" || r.People != 100 || r.Inferred != 1 ||
		r.Hours[0] == nil || *r.Hours[0] != 29 || r.Hours[1] != nil || r.CI90 != [2]int64{80, 120} {
		t.Fatalf("%+v %v", r, err)
	}
}
func TestCoverageAndRounding(t *testing.T) {
	n := int64(6)
	r, err := Population(Counts{Observed: 10, Cell: 10, Detection: 1}, []*int64{&n})
	if err != nil || r.Method != "coverage" || r.People != 14 || *r.Hours[0] != 9 || r.CI90[0] < 10 {
		t.Fatal(r, err)
	}
	zero, err := Population(Counts{}, nil)
	if err != nil || zero.People != 0 || zero.CI90 != [2]int64{} {
		t.Fatal(zero, err)
	}
}
func TestMethodThresholds(t *testing.T) {
	for _, c := range []Counts{{Observed: 20, Cell: 15, Other: 15, Overlap: 10}, {Observed: 21, Cell: 15, Other: 15, Overlap: 9}, {Observed: 19, Cell: 15, Other: 14, Overlap: 10}} {
		r, err := Population(c, nil)
		if err != nil || (r.Method == "chapman") != (c.Observed == 20) {
			t.Fatal(c, r, err)
		}
	}
}
func TestRejectInconsistentCounts(t *testing.T) {
	for _, c := range []Counts{{Overlap: 1}, {Cell: 2, Other: 3, Observed: 4}, {Detection: 1.1}, {Inferred: -1}} {
		if _, err := Population(c, nil); err == nil {
			t.Fatal(c)
		}
	}
	n := int64(1)
	if _, err := Population(Counts{}, []*int64{&n}); err == nil {
		t.Fatal("hour exceeds total")
	}
}
