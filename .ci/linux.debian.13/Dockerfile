FROM debian:trixie-slim
LABEL maintainer="Tobias Junghans <tobydox@veyon.io>"

RUN \
	apt-get update && \
	apt-get install --no-install-recommends -y \
		dpkg-dev \
		ca-certificates git binutils gcc g++ ninja-build cmake file fakeroot bzip2 \
		qt6-base-dev qt6-5compat-dev qt6-l10n-tools qt6-tools-dev qt6-declarative-dev qt6-httpserver-dev qt6-websockets-dev \
		libpipewire-0.3-dev libspa-0.2-dev \
		xorg-dev \
		libfakekey-dev \
		libpng-dev libjpeg-dev zlib1g-dev liblzo2-dev \
		libssl-dev \
		libpam0g-dev \
		libproc2-dev \
		libldap2-dev \
		libsasl2-dev \
		libqca-qt6-dev libqca-qt6-plugins \
		libavcodec-dev libavformat-dev libavutil-dev libswscale-dev \
		&& \
	apt-get clean && \
	rm -rf /var/lib/apt/lists/*
