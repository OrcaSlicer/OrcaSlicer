
# This ensures dependencies don't use SDK features which are not available in the version specified by Deployment target
# That can happen when one uses a recent SDK but specifies an older Deployment target
set(DEP_WERRORS_SDK "-Werror=partial-availability -Werror=unguarded-availability -Werror=unguarded-availability-new")

set(DEP_CMAKE_OPTS
    "-DCMAKE_POSITION_INDEPENDENT_CODE=ON"
    "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}"
    "-DCMAKE_OSX_DEPLOYMENT_TARGET=${DEP_OSX_TARGET}"
    "-DCMAKE_CXX_FLAGS=${DEP_WERRORS_SDK}"
    "-DCMAKE_C_FLAGS=${DEP_WERRORS_SDK}"
    "-DCMAKE_FIND_FRAMEWORK=LAST"
    "-DCMAKE_FIND_APPBUNDLE=LAST"
)

include("deps-unix-common.cmake")


# ExternalProject_Add(dep_boost
#     EXCLUDE_FROM_ALL 1
#     URL "https://dl.bintray.com/boostorg/release/1.75.0/source/boost_1_75_0.tar.gz"
#     URL_HASH SHA256=aeb26f80e80945e82ee93e5939baebdca47b9dee80a07d3144be1e1a6a66dd6a
#     BUILD_IN_SOURCE 1
#     CONFIGURE_COMMAND ./bootstrap.sh
#         --with-toolset=clang
#         --with-libraries=system,iostreams,filesystem,thread,log,locale,regex,date_time
#         "--prefix=${DESTDIR}/usr/local"
#     BUILD_COMMAND ./b2
#         -j ${NPROC}
#         --reconfigure
#         toolset=clang
#         link=static
#         variant=release
#         threading=multi
#         boost.locale.icu=off
#         --disable-icu
#         "cflags=-fPIC -mmacosx-version-min=${DEP_OSX_TARGET}"
#         "cxxflags=-fPIC -mmacosx-version-min=${DEP_OSX_TARGET}"
#         "mflags=-fPIC -mmacosx-version-min=${DEP_OSX_TARGET}"
#         "mmflags=-fPIC -mmacosx-version-min=${DEP_OSX_TARGET}"
#         install
#     INSTALL_COMMAND ""   # b2 does that already
# )

# ExternalProject_Add(dep_libcurl
#     EXCLUDE_FROM_ALL 1
#     URL "https://curl.haxx.se/download/curl-7.58.0.tar.gz"
#     URL_HASH SHA256=cc245bf9a1a42a45df491501d97d5593392a03f7b4f07b952793518d97666115
#     BUILD_IN_SOURCE 1
#     CONFIGURE_COMMAND ./configure
#         --enable-static
#         --disable-shared
#         "--with-ssl=${DESTDIR}/usr/local"
#         --with-pic
#         --enable-ipv6
#         --enable-versioned-symbols
#         --enable-threaded-resolver
#         --with-darwinssl
#         --without-ssl     # disables OpenSSL
#         --disable-ldap
#         --disable-ldaps
#         --disable-manual
#         --disable-rtsp
#         --disable-dict
#         --disable-telnet
#         --disable-pop3
#         --disable-imap
#         --disable-smb
#         --disable-smtp
#         --disable-gopher
#         --without-gssapi
#         --without-libpsl
#         --without-libidn2
#         --without-gnutls
#         --without-polarssl
#         --without-mbedtls
#         --without-cyassl
#         --without-nss
#         --without-axtls
#         --without-brotli
#         --without-libmetalink
#         --without-libssh
#         --without-libssh2
#         --without-librtmp
#         --without-nghttp2
#         --without-zsh-functions-dir
#     BUILD_COMMAND make "-j${NPROC}"
#     INSTALL_COMMAND make install "DESTDIR=${DESTDIR}"
# )

# add_dependencies(dep_openvdb dep_boost)

# Sparkle 2 ships as a signed, prebuilt Sparkle.framework: there is nothing to build.
# It is unpacked beside the other frameworks in the deps prefix, where the slicer
# project finds it with find_library().
#
# The SHA256 is of the 2.9.6 release asset as published, computed from the download
# itself. Configure refuses a digest that is not a 64-digit hex string, so an
# unverified download cannot slip into a build.
#
# 2.9.x on purpose: Sparkle 2.10 raised the framework's own floor to macOS 12.0, and a
# framework that will not load raises the application's floor with it. 2.9.6 carries
# 10.13 in its x86_64 slice and 11.0 in its arm64 one, so the deployment target decides
# how far back a build reaches. Moving past 2.9.x raises that floor again.
set(SPARKLE_VERSION "2.9.6")
set(SPARKLE_SHA256 "52bf9e88cdd972fc0c81501377a880e90d47031bd8ca5462488f843e2609e192")

# CMake's regex has no bounded repetition, so the length is checked separately and
# the shape is "hex digits only".
string(LENGTH "${SPARKLE_SHA256}" _sparkle_sha_len)
if (NOT _sparkle_sha_len EQUAL 64 OR NOT SPARKLE_SHA256 MATCHES "^[0-9a-fA-F]+$")
    message(FATAL_ERROR "SPARKLE_SHA256 is not a SHA256 digest, so Sparkle-${SPARKLE_VERSION}.tar.xz "
                        "would be downloaded unverified. Put the release asset's digest into deps/deps-macos.cmake.")
endif ()

ExternalProject_Add(dep_Sparkle
    URL "https://github.com/sparkle-project/Sparkle/releases/download/${SPARKLE_VERSION}/Sparkle-${SPARKLE_VERSION}.tar.xz"
    URL_HASH SHA256=${SPARKLE_SHA256}
    DOWNLOAD_DIR ${DEP_DOWNLOAD_DIR}/Sparkle
    CONFIGURE_COMMAND ""
    BUILD_COMMAND ""
    # ditto keeps the framework's version symlinks; copy_directory would resolve them
    # and invalidate its signature. It does not create the parent directory.
    INSTALL_COMMAND ${CMAKE_COMMAND} -E make_directory "${DESTDIR}/Library/Frameworks"
            COMMAND ditto "<SOURCE_DIR>/Sparkle.framework" "${DESTDIR}/Library/Frameworks/Sparkle.framework"
)

set(SPARKLE_PKG dep_Sparkle)
