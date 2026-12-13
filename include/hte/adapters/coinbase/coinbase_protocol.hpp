#pragma once

// Coinbase Advanced Trade public market data protocol constants.
//
// Source of truth (consulted 2026-12-12):
// - WebSocket overview, channels, rate limits:
//   https://docs.cdp.coinbase.com/coinbase-app/advanced-trade-apis/websocket/websocket-overview
//   https://docs.cdp.coinbase.com/coinbase-app/advanced-trade-apis/websocket/websocket-channels
//   https://docs.cdp.coinbase.com/coinbase-app/advanced-trade-apis/websocket/websocket-rate-limits
// - AsyncAPI spec (message schemas):
//   https://docs.cdp.coinbase.com/api-reference/advanced-trade-api/advanced-trade-asyncapi.json
// - Get Public Product (REST):
//   https://docs.cdp.coinbase.com/api-reference/advanced-trade-api/rest-api/public/get-public-product
//
// Key documented facts this implementation relies on:
// - Public endpoint wss://advanced-trade-ws.coinbase.com; no JWT for public channels.
// - One channel per subscribe message; a subscribe must arrive within 5 s.
// - Most channels close after 60-90 s without updates; subscribe to
//   `heartbeats` (one message per second) to keep the connection open.
// - level2 messages arrive on channel "l2_data"; events are "snapshot" or
//   "update"; new_quantity is the absolute size, "0" removes the level.
// - market_trades `side` is the maker's side.
// - Every message carries `sequence_num` for detecting drops/reordering.
// - Unknown message types may be added at any time and must be ignored.
// - Connections and unauthenticated messages: 8 per second per IP.

#include <span>
#include <string>
#include <string_view>

namespace hte::coinbase {

inline constexpr std::string_view kWebSocketHost = "advanced-trade-ws.coinbase.com";
inline constexpr std::string_view kWebSocketPort = "443";
inline constexpr std::string_view kWebSocketTarget = "/";

inline constexpr std::string_view kRestHost = "api.coinbase.com";
inline constexpr std::string_view kRestPort = "443";
/// GET {kPublicProductPath}{product_id}
inline constexpr std::string_view kPublicProductPath = "/api/v3/brokerage/market/products/";

inline constexpr std::string_view kChannelHeartbeats = "heartbeats";
inline constexpr std::string_view kChannelLevel2 = "level2";
inline constexpr std::string_view kChannelMarketTrades = "market_trades";

/// True if `product_id` looks like a Coinbase product id (e.g. "BTC-USD"):
/// 3..32 chars of [A-Z0-9-]. Used to refuse injecting arbitrary text into
/// subscribe messages and URLs.
[[nodiscard]] bool is_valid_product_id(std::string_view product_id) noexcept;

/// Builds a subscribe message for one channel, e.g.
/// {"type":"subscribe","channel":"level2","product_ids":["BTC-USD"]}.
/// `product_ids` may be empty (heartbeats). Precondition: ids are valid.
[[nodiscard]] std::string make_subscribe_message(std::string_view channel,
                                                 std::span<const std::string> product_ids);

}  // namespace hte::coinbase
