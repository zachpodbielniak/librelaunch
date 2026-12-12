# librelaunch build and test image (CI only; builds never need it).
#   podman build -t librelaunch-ci -f Containerfile .
#   podman run --rm -v "$PWD":/src:Z librelaunch-ci
FROM registry.fedoraproject.org/fedora:44

RUN dnf -y install \
        gcc make pkgconf-pkg-config git \
        glib2-devel gtk4-devel libadwaita-devel json-glib-devel libsoup3-devel libarchive-devel \
        sqlite-devel libyaml-devel luajit-devel gobject-introspection-devel \
        libsecret-devel libffi-devel \
        python3-gobject squashfs-tools icoutils xorg-x11-server-Xvfb \
    && dnf clean all

WORKDIR /src
# the whole gate: build, tests, ASan, a library without GTK, layering, docs
CMD ["sh", "-c", "git config --global --add safe.directory /src && git submodule update --init --recursive && make release-check"]
