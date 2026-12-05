# Toolchain for building mpcrate for the MPC Sample (aarch64).
# Ubuntu 24.04: glibc 2.39 and alsa-lib 1.2.11, the same versions as on the MPC.
# The base image is pinned by digest; it was cross-checked against docker-library/repo-info.
FROM ubuntu@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391

# apt verifies the signed Ubuntu archive; packages come only from the official archive.
RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        gcc libc6-dev libasound2-dev binutils file \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
