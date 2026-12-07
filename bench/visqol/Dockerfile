# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 Antun Koncic
# ViSQOL v3, built on Linux (bench/README.md).
#
# ViSQOL's pinned Bazel toolchain does not work on current macOS, so the
# benchmark's quality metric is built and run in a container. Nothing here
# is part of the format's tooling.
#
#   docker build -t lfac-visqol bench/visqol
#
# The build fetches ViSQOL and everything it depends on, TensorFlow among
# them. It needs several GB of disk and is slow.
FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential ca-certificates curl git python3 python3-dev python3-numpy \
        python3-pip python-is-python3 unzip zip \
    && rm -rf /var/lib/apt/lists/* \
    && pip3 install --no-cache-dir absl-py

# Bazelisk reads ViSQOL's .bazelversion and fetches that Bazel.
ARG TARGETARCH
RUN curl -fsSL -o /usr/local/bin/bazel \
        https://github.com/bazelbuild/bazelisk/releases/download/v1.25.0/bazelisk-linux-${TARGETARCH} \
    && chmod +x /usr/local/bin/bazel

# The revision is pinned so that a rebuild scores the same way.
ARG VISQOL_REV=master
RUN git clone https://github.com/google/visqol.git /visqol \
    && cd /visqol && git checkout ${VISQOL_REV} && git rev-parse HEAD > /visqol/REVISION

WORKDIR /visqol
# Few jobs and a memory ceiling: a default Docker VM has 4 GB.
RUN bazel build :visqol -c opt --jobs=3 --local_ram_resources=3072 \
    && cp bazel-bin/visqol /usr/local/bin/visqol \
    && mkdir -p /visqol-model && cp -r model/* /visqol-model/ \
    && bazel clean --expunge && rm -rf /root/.cache/bazel

ENTRYPOINT ["/usr/local/bin/visqol"]
