#pragma once

// Shared TLS setup for the HTTPS and WebSocket clients (private header).

#include <string>

#include <boost/asio/ssl.hpp>
#include <openssl/ssl.h>

namespace hte::net::detail {

/// Client context: TLS 1.2+, verify peer against the system trust store.
inline boost::asio::ssl::context make_client_tls_context() {
    boost::asio::ssl::context context{boost::asio::ssl::context::tls_client};
    context.set_default_verify_paths();
    context.set_verify_mode(boost::asio::ssl::verify_peer);
    SSL_CTX_set_min_proto_version(context.native_handle(), TLS1_2_VERSION);
    return context;
}

/// Sets SNI and hostname verification on a stream before the handshake.
/// Returns false if SNI could not be set.
template <typename SslStream>
bool configure_client_stream(SslStream& stream, const std::string& host) {
    // Equivalent to the SSL_set_tlsext_host_name() macro, without its C cast.
    if (SSL_ctrl(stream.native_handle(), SSL_CTRL_SET_TLSEXT_HOSTNAME, TLSEXT_NAMETYPE_host_name,
                 static_cast<void*>(const_cast<char*>(host.c_str()))) != 1) {
        return false;
    }
    stream.set_verify_callback(boost::asio::ssl::host_name_verification(host));
    return true;
}

}  // namespace hte::net::detail
