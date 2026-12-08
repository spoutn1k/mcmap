FROM ubuntu:24.04

ARG DEBIAN_FRONTEND=noninteractive
ENV TZ=Etc/PDT 
RUN apt-get update &&  apt-get install -y \
    git make g++ libpng-dev cmake libfmt-dev zlib1g-dev libspdlog-dev qt6-base-dev qt6-tools-dev

# install nfpm
RUN echo 'deb [trusted=yes] https://repo.goreleaser.com/apt/ /' | tee /etc/apt/sources.list.d/goreleaser.list && \
   apt-get update && apt-get install -y nfpm

COPY . /mcmap
