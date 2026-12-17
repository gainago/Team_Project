package trassa

object MetricsTest {
  def main(args: Array[String]): Unit = {
    val empty = Metrics.score(0, 0, 0, 0, Array.empty, Array.empty)
    assert(Seq(empty.recall, empty.precision, empty.mean, empty.median, empty.mape,
               empty.coverage).forall(_.isEmpty) && empty.sampleCount == 0)

    val points = Array(30d, 0d, 8d, 2d)
    val run = Metrics.score(15, 20, 2, 4, points,
      Array(Window(0, 0, 0, 0), Window(4, 3, 1, 4), Window(8, 12, 9, 14)))
    assert(run.recall.contains(.75) && run.precision.contains(.5))
    assert(run.mean.contains(10) && run.median.contains(5) && points(0) == 30)
    assert(run.mape.contains(.375) && run.coverage.contains(.5) && run.sampleCount == 2)
    assert(run.comparisons.toList == List(Comparison(None, true), Comparison(Some(.25), true),
                                           Comparison(Some(.5), false)))

    val odd = Metrics.score(0, 1, 0, 1, Array(100d, 1d, 9d), Array(Window(1, 1, 1, 2)))
    assert(odd.median.contains(9) && odd.mape.contains(0) && odd.coverage.contains(1))
    println("Scala metrics passed")
  }
}
