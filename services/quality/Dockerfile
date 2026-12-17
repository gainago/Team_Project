FROM eclipse-temurin:21-jdk-alpine AS build
WORKDIR /src
COPY build.sh jars.sha256 ./
RUN ./build.sh --deps
COPY src src
COPY test test
RUN ./build.sh

FROM eclipse-temurin:21-jre-alpine
WORKDIR /app
COPY --from=build /src/build/classes classes
COPY --from=build /src/build/jars/scala-library.jar /src/build/jars/gson.jar lib/
USER 65532:65532
EXPOSE 8082
HEALTHCHECK --interval=10s --timeout=4s --retries=4 CMD ["java", "-cp", "classes:lib/*", "trassa.Quality", "--health"]
ENTRYPOINT ["java", "-Xmx128m", "-Dsun.net.httpserver.maxReqTime=5", "-cp", "classes:lib/*", "trassa.Quality"]
