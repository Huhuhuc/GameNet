FROM debian:bookworm-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends build-essential cmake python3
WORKDIR /app
COPY . .
RUN cmake -S . -B out -DCMAKE_BUILD_TYPE=Release && cmake --build out -j 2 && ctest --test-dir out --output-on-failure

FROM debian:bookworm-slim
RUN apt-get update && apt-get install -y --no-install-recommends python3 libstdc++6 && rm -rf /var/lib/apt/lists/*
WORKDIR /app
COPY --from=build /app/out/scene_server /app/out/replay ./build/
COPY tests ./tests/
COPY tools ./tools/
COPY data ./data/
COPY third_party/licenses ./licenses/
USER 65534
CMD ["python3","tests/bot.py","build/scene_server","--rooms","4","--workers","2","--clients","40","--monsters","4","--seconds","5"]
