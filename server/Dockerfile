# Stage 1: Build + unit tests (a failing ctest fails the image build)
FROM debian:bookworm AS builder

RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    ca-certificates \
    cmake \
    git \
    libsqlite3-dev \
    libssl-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src

COPY CMakeLists.txt ./
COPY src ./src
COPY tests ./tests

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DTQTR_BUILD_TESTS=ON \
    && cmake --build build --parallel "$(nproc)" \
    && ctest --test-dir build --output-on-failure

# Licenses of everything linked into the binary; they must accompany it. nlohmann/json and IXWebSocket contain code of
# other authors, named only in the source files: in the SPDX lines, and in the comment at the top of each file.
RUN mkdir /licenses && cd build/_deps \
    && cp httplib-src/LICENSE /licenses/cpp-httplib.txt \
    && cp nlohmann_json-src/LICENSE.MIT /licenses/nlohmann-json.txt \
    && (cd nlohmann_json-src/include/nlohmann \
        && awk '/SPDX-FileCopyrightText/ && !seen[$0]++' \
            detail/conversions/to_chars.hpp detail/output/serializer.hpp thirdparty/hedley/hedley.hpp) \
        >> /licenses/nlohmann-json.txt \
    && cp ixwebsocket-src/LICENSE.txt /licenses/IXWebSocket.txt \
    && (cd ixwebsocket-src/ixwebsocket \
        && awk 'FNR == 1 { print ""; top = 1 } top; /\*\// { top = 0 }' \
            IXBase64.h IXUrlParser.cpp IXUtf8Validator.h IXWebSocketPerMessageDeflate.cpp IXWebSocketTransport.cpp) \
        >> /licenses/IXWebSocket.txt

# Stage 2: Runtime
FROM debian:bookworm-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    libsqlite3-0 \
    libssl3 \
    && rm -rf /var/lib/apt/lists/* \
    && groupadd --system --gid 10001 tqtr \
    && useradd --system --uid 10001 --gid tqtr --no-create-home --shell /usr/sbin/nologin tqtr \
    && mkdir -p /data \
    && chown tqtr:tqtr /data

WORKDIR /app

COPY --from=builder /src/build/tqtr_server /app/tqtr_server
COPY --from=builder /licenses /app/licenses
COPY LICENSE /app/licenses/tqtr.txt

ENV PORT=8080
ENV SSE_PORT=8081
ENV DB_PATH=/data/tqtr.db

VOLUME ["/data"]
EXPOSE 8080 8081

USER tqtr:tqtr

ENTRYPOINT ["/app/tqtr_server"]
