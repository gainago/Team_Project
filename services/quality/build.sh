#!/bin/sh
set -eu
cd "$(dirname "$0")"
BUILD=${BUILD:-"$PWD/build"}
JARS=${JARS:-"$BUILD/jars"}
mkdir -p "$JARS" "$BUILD/classes" "$BUILD/tests"

fetch() {
    dest="$JARS/$1.jar"
    if [ ! -f "$dest" ]; then
        url="https://repo.maven.apache.org/maven2/$2/$1/$3/$1-$3.jar"
        if command -v curl >/dev/null; then
            curl -fsSL --retry 3 "$url" -o "$dest.part"
        else
            wget -q -O "$dest.part" "$url"
        fi
        mv "$dest.part" "$dest"
    fi
}
for artifact in scala-library scala-reflect scala-compiler; do
    fetch "$artifact" org/scala-lang 2.13.16
done
fetch gson com/google/code/gson 2.13.2
checksums="$PWD/jars.sha256"
(cd "$JARS" && sha256sum -c "$checksums")
[ "${1:-}" != --deps ] || exit 0

scala_lib="$JARS/scala-library.jar"
compile() {
    java -cp "$scala_lib:$JARS/scala-compiler.jar:$JARS/scala-reflect.jar" scala.tools.nsc.Main \
        -encoding UTF-8 -classpath "$BUILD/classes:$scala_lib" "$@"
}
compile -d "$BUILD/classes" src/Metrics.scala
compile -d "$BUILD/tests" test/MetricsTest.scala
java -cp "$BUILD/tests:$BUILD/classes:$scala_lib" trassa.MetricsTest

cp="$BUILD/classes:$scala_lib:$JARS/gson.jar"
javac --release 21 -encoding UTF-8 -cp "$cp" -d "$BUILD/classes" src/Quality.java
javac --release 21 -encoding UTF-8 -cp "$cp" -d "$BUILD/tests" test/QualityTest.java
java -ea -cp "$BUILD/tests:$cp" trassa.QualityTest
