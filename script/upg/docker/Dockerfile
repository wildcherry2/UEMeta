ARG BASE_IMAGE=ubuntu:20.04
FROM ${BASE_IMAGE}

ARG HOST_UID
ARG HOST_GID
ARG UE_PACKAGES
ARG UE_CLANG
ARG UE_LLD

RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        sudo git ca-certificates curl build-essential rsync unzip \
        xdg-utils desktop-file-utils shared-mime-info tzdata \
        $UE_PACKAGES ${UE_CLANG:+clang-$UE_CLANG} ${UE_LLD:+lld-$UE_LLD} \
    && ln -snf /usr/share/zoneinfo/Etc/UTC /etc/localtime \
    && groupadd -f -g "$HOST_GID" uemeta \
    && if [ "$HOST_UID" = 0 ]; then mkdir -p /home/uemeta; \
       else useradd -m -u "$HOST_UID" -g "$HOST_GID" uemeta; fi \
    && printf '%s\n' 'uemeta ALL=(root) NOPASSWD: /usr/bin/apt-get' > /etc/sudoers.d/uemeta \
    && chmod 0440 /etc/sudoers.d/uemeta \
    && if [ -n "$UE_CLANG" ]; then \
        ln -s "/usr/bin/clang-$UE_CLANG" /usr/local/bin/clang \
        && ln -s "/usr/bin/clang++-$UE_CLANG" /usr/local/bin/clang++ \
        && clang++ --version; fi \
    && if [ -n "$UE_LLD" ]; then \
        ln -s "/usr/bin/ld.lld-$UE_LLD" /usr/local/bin/ld.lld \
        && ld.lld --version; fi
