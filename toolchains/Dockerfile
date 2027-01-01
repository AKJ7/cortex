# What cx's toolchains are built in. Debian 11's glibc 2.31 is the oldest the compilers then run
# with (release.py's MIN_GLIBC). The image and the day of the packages are
# fixed, so the same archives can be built again: Debian 11 gets no more updates, and its mirrors
# lose packages.
FROM debian:11@sha256:6f519a81440354a85eb592c5f32109ab80605f6b892455983a6f618bf87fabe9 AS build
RUN snapshot=http://snapshot.debian.org/archive \
    && printf 'deb %s bullseye main\ndeb %s bullseye-security main\n' \
        "$snapshot/debian/20260701T000000Z" "$snapshot/debian-security/20260701T000000Z" > /etc/apt/sources.list \
    && printf 'Acquire::Check-Valid-Until "false";\nAcquire::Retries "5";\n' > /etc/apt/apt.conf.d/snapshot \
    && apt-get update && apt-get install -y --no-install-recommends --allow-downgrades \
        bison bzip2 ca-certificates file flex g++ gawk gcc libc6-dev m4 make patch perl python3 \
        rsync texinfo xz-utils \
    && rm -rf /var/lib/apt/lists/*

# What they are tried out in (test.sh). Debian 11's own QEMU 5.2 crashes when a Cortex-M program asks for its
# heap by semihosting, as newlib's startup code does, and has no semihosting for RISC-V. A stage of its own,
# because the newer one brings newer kernel headers, which would change the compilers. The backports were
# removed later, hence the older day.
FROM build AS test
RUN printf 'deb http://snapshot.debian.org/archive/debian/20240601T000000Z bullseye-backports main\n' \
        > /etc/apt/sources.list.d/backports.list \
    && apt-get update && apt-get install -y --no-install-recommends -t bullseye-backports \
        qemu-system-arm qemu-system-misc qemu-user-static \
    && rm -rf /var/lib/apt/lists/*
