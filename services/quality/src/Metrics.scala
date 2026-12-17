package trassa

final case class Window(truth: Long, estimate: Long, low: Long, high: Long)
final case class Comparison(error: Option[Double], covered: Boolean)
final case class Score(recall: Option[Double], precision: Option[Double],
                       mean: Option[Double], median: Option[Double],
                       mape: Option[Double], coverage: Option[Double],
                       sampleCount: Int, comparisons: Array[Comparison])

object Metrics {
  private def ratio(n: Double, d: Double): Option[Double] =
    Option.when(d > 0)(n / d)

  def score(matched: Double, total: Double, correct: Long, linked: Long,
            distances: Array[Double], windows: Array[Window]): Score = {
    val sorted = distances.sorted
    val n = sorted.length
    val median = Option.when(n > 0)((sorted((n - 1) / 2) + sorted(n / 2)) / 2)
    val comparisons = windows.map { w =>
      val difference = math.abs(w.estimate.toDouble - w.truth)
      Comparison(ratio(difference, w.truth.toDouble), w.low <= w.truth && w.truth <= w.high)
    }
    // A window with no reference travellers stays visible, but contributes
    // to neither aggregate. Both metrics must use the same denominator.
    val valid = comparisons.filter(_.error.isDefined)
    val errors = valid.iterator.flatMap(_.error).sum
    Score(ratio(matched, total), ratio(correct.toDouble, linked.toDouble),
          ratio(distances.sum, n), median, ratio(errors, valid.length),
          ratio(valid.count(_.covered), valid.length), valid.length, comparisons)
  }
}
