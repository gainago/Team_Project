FROM ubuntu:24.04 AS build
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends build-essential cmake git ca-certificates libboost-dev libssl-dev zlib1g-dev uuid-dev libjsoncpp-dev nlohmann-json3-dev libxxhash-dev libgtest-dev libpq-dev && rm -rf /var/lib/apt/lists/*
RUN git clone --depth 1 --branch v1.9.10 --recurse-submodules --shallow-submodules https://github.com/drogonframework/drogon.git /deps/drogon && cmake -S /deps/drogon -B /deps/drogon/build -DCMAKE_BUILD_TYPE=Release -DBUILD_CTL=OFF -DBUILD_EXAMPLES=OFF -DBUILD_ORM=OFF -DBUILD_TESTING=OFF -DBUILD_BROTLI=OFF -DBUILD_YAML_CONFIG=OFF && cmake --build /deps/drogon/build -j 4 && cmake --install /deps/drogon/build
RUN git clone --depth 1 --branch v4.1.0 https://github.com/uber/h3.git /deps/h3 && cmake -S /deps/h3 -B /deps/h3/build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DBUILD_BENCHMARKS=OFF -DBUILD_FILTERS=OFF -DBUILD_GENERATORS=OFF -DENABLE_DOCS=OFF && cmake --build /deps/h3/build -j 4 && cmake --install /deps/h3/build
WORKDIR /src
COPY CMakeLists.txt ./
COPY core core
COPY gateway/*.cpp gateway/*.hpp gateway/
COPY team-a team-a
COPY team-b team-b
COPY tests tests
COPY config config
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j 3 && ctest --test-dir build --output-on-failure
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends ca-certificates curl libssl3t64 libjsoncpp25 libuuid1 zlib1g libpq5 && rm -rf /var/lib/apt/lists/* && useradd -m -u 10001 trassa
WORKDIR /app
COPY --from=build /src/build/trassa /usr/local/bin/trassa
COPY gateway/static gateway/static
COPY config config
COPY data data
COPY db/migrations/postgres/002_native_storage.sql db/migrations/postgres/
RUN mkdir -p .runtime && chown -R trassa:trassa /app
USER trassa
EXPOSE 8080
HEALTHCHECK --interval=15s --timeout=5s --start-period=180s CMD curl -fsS http://localhost:8080/api/v1/health || exit 1
CMD ["trassa", "--root", "/app", "--port", "8080"]
