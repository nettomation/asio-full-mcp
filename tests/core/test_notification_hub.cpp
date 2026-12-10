// Copyright 2026 Ocenasek Labs, s.r.o.
// SPDX-License-Identifier: Apache-2.0

#include "asio_full_mcp/testing/test_framework.hpp"
#include "asio_full_mcp/notification_hub.hpp"

TEST_CASE("NotificationHub delivers a published message to a subscriber") {
    net::io_context ioc;
    NotificationHub hub;

    auto [sub_id, channel] = hub.subscribe(ioc.get_executor());

    bool received = false;
    json received_payload;

    net::co_spawn(ioc, [&]() -> net::awaitable<void> {
        boost::system::error_code ec;
        json note = co_await channel->async_receive(net::redirect_error(net::use_awaitable, ec));
        if (!ec) {
            received = true;
            received_payload = std::move(note);
        }
    }, net::detached);

    // Publish happens "synchronously" (try_send), so run the io_context
    // once after publishing to let the pending async_receive complete.
    net::post(ioc, [&]() {
        hub.publish("notifications/tools/list_changed");
    });

    ioc.run();

    REQUIRE(received);
    REQUIRE_EQ(received_payload["method"].get<std::string>(), std::string("notifications/tools/list_changed"));
    REQUIRE_EQ(received_payload["jsonrpc"].get<std::string>(), std::string("2.0"));

    hub.unsubscribe(sub_id);
}

TEST_CASE("NotificationHub delivers to multiple subscribers") {
    net::io_context ioc;
    NotificationHub hub;

    auto [id1, ch1] = hub.subscribe(ioc.get_executor());
    auto [id2, ch2] = hub.subscribe(ioc.get_executor());

    int received_count = 0;

    net::co_spawn(ioc, [&]() -> net::awaitable<void> {
        boost::system::error_code ec;
        co_await ch1->async_receive(net::redirect_error(net::use_awaitable, ec));
        if (!ec) ++received_count;
    }, net::detached);

    net::co_spawn(ioc, [&]() -> net::awaitable<void> {
        boost::system::error_code ec;
        co_await ch2->async_receive(net::redirect_error(net::use_awaitable, ec));
        if (!ec) ++received_count;
    }, net::detached);

    net::post(ioc, [&]() {
        hub.publish("notifications/resources/list_changed");
    });

    ioc.run();

    REQUIRE_EQ(received_count, 2);

    hub.unsubscribe(id1);
    hub.unsubscribe(id2);
}

TEST_CASE("NotificationHub unsubscribe closes the channel") {
    net::io_context ioc;
    NotificationHub hub;

    auto [sub_id, channel] = hub.subscribe(ioc.get_executor());

    bool got_error = false;

    net::co_spawn(ioc, [&]() -> net::awaitable<void> {
        boost::system::error_code ec;
        co_await channel->async_receive(net::redirect_error(net::use_awaitable, ec));
        if (ec) got_error = true;
    }, net::detached);

    net::post(ioc, [&]() {
        hub.unsubscribe(sub_id);
    });

    ioc.run();

    REQUIRE(got_error);
}

TEST_CASE("NotificationHub publish with no subscribers does not throw") {
    NotificationHub hub;
    hub.publish("notifications/prompts/list_changed");
    // No assertion needed beyond "it didn't crash/throw".
}
