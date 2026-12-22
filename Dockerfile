# Collector image (multi-stage). Dependencies come from Ubuntu packages, so the
# FetchContent fallbacks in cmake/Dependencies.cmake are only used for
# cpp-httplib (not packaged in 22.04) and nothing is built from source.
FROM ubuntu:22.04 AS build
ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential cmake pkg-config ca-certificates git \
        libx264-dev nlohmann-json3-dev libgtest-dev libcurl4-openssl-dev \
        libopencv-videoio-dev libopencv-imgproc-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake cmake
COPY src src
COPY tests tests
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DGMSL_BUNDLE_X264=OFF \
    && cmake --build build -j"$(nproc)" \
    && ctest --test-dir build --output-on-failure -L unit

FROM ubuntu:22.04
ARG DEBIAN_FRONTEND=noninteractive
# ffmpeg decodes the file/network inputs (video.backend) and OpenCV reads webcams; libcurl sends status reports.
RUN apt-get update && apt-get install -y --no-install-recommends libx264-163 libcurl4 ca-certificates ffmpeg \
        libopencv-videoio4.5d libopencv-imgproc4.5d \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10001 gmsl && mkdir -p /data && chown gmsl /data
COPY --from=build /src/build/src/gmsl_collector /usr/local/bin/gmsl_collector
COPY config /etc/gmsl
# Sample inputs for config/file_input.json, whose paths are relative to this directory:
#   docker run --rm -v "$PWD/out:/data" <image> --config /etc/gmsl/file_input.json --output /data
COPY samples/input /usr/share/gmsl/samples/input
WORKDIR /usr/share/gmsl
USER gmsl
VOLUME ["/data"]
ENTRYPOINT ["gmsl_collector"]
CMD ["--config", "/etc/gmsl/docker.json"]
