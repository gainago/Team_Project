// Package estimate turns anonymous counts into population estimates.
package estimate

import (
	"errors"
	"math"
)

// Cell and Other are sets of distinct people. A person seen by both
// channels contributes to the intersection once.
type Counts struct {
	Observed  int64   `json:"observed"`
	Other     int64   `json:"other"`
	Cell      int64   `json:"cell"`
	Overlap   int64   `json:"overlap"`
	Inferred  int64   `json:"inferred"`
	Detection float64 `json:"detection"`
}

type Result struct {
	People   int64    `json:"people"`
	Inferred int64    `json:"inferred"`
	CI90     [2]int64 `json:"ci90"`
	Method   string   `json:"method"`
	Hours    []*int64 `json:"hours"`
}

func round(n float64) int64 { return int64(math.Round(n)) }

// Population calculates the estimate before rounding so that each hour
// receives the same unrounded correction as the whole interval.
func Population(c Counts, hours []*int64) (Result, error) {
	if c.Cell < 0 || c.Other < 0 || c.Overlap < 0 || c.Overlap > min(c.Cell, c.Other) ||
		c.Observed < 0 || c.Observed > 1<<32 || c.Cell > c.Observed || c.Other > c.Observed ||
		c.Observed != c.Cell+c.Other-c.Overlap || c.Inferred < 0 || c.Inferred > 1<<32 ||
		math.IsNaN(c.Detection) || c.Detection < 0 || c.Detection > 1 {
		return Result{}, errors.New("inconsistent channel counts or detection")
	}
	observed, extra := float64(c.Observed), float64(c.Inferred)*0.55
	var people, variance float64
	method := "coverage"
	if c.Overlap >= 10 && c.Cell >= 15 && c.Other >= 15 {
		method = "chapman"
		a, b, m := float64(c.Other+1), float64(c.Cell+1), float64(c.Overlap+1)
		people = math.Max(observed+extra, a*b/m-1+extra)
		variance = a * b * (a - m) * (b - m) / (m * m * (m + 1))
	} else {
		coverage := math.Max(0.30, math.Min(0.85, 0.35+c.Detection*0.35))
		people = (observed + extra) / coverage
		variance = people * (1 - coverage) / coverage
	}
	margin := 1.645 * math.Sqrt(math.Max(variance, people*0.10))
	result := Result{People: round(people), Inferred: round(extra), Method: method,
		CI90:  [2]int64{round(math.Max(observed, people-margin)), round(people + margin)},
		Hours: make([]*int64, len(hours))}
	factor := 1.0
	if observed > 0 {
		factor = people / observed
	}
	for i, n := range hours {
		if n == nil {
			continue
		} // Withheld by the gateway. Never impute a hidden group.
		if *n < 0 || *n > c.Observed {
			return Result{}, errors.New("invalid hourly count")
		}
		value := round(float64(*n) * factor)
		result.Hours[i] = &value
	}
	return result, nil
}
