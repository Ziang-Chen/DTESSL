# Standard reproducible Linux verification environment; source is mounted read-only.
FROM debian:12-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ cmake make ca-certificates && rm -rf /var/lib/apt/lists/*
WORKDIR /build
CMD ["sh", "-c", "cmake -S /source -B /build -DCMAKE_BUILD_TYPE=Release && cmake --build /build -j 4 && ctest --test-dir /build --output-on-failure"]
