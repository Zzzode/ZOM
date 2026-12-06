// Copyright (c) 2016 Sandstorm Development Group, Inc. and contributors
// Licensed under the MIT License:
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#if ZC_HAS_OPENSSL

#if _WIN32
#include <zc/core/win32-api-version.h>
#endif

#include <openssl/opensslv.h>
#include <stdlib.h>

#include "zc/http/http.h"
#include "zc/tls/tls.h"

#if _WIN32
#include <winsock2.h>
#include <zc/core/windows-sanity.h>
#else
#include <sys/socket.h>
#endif

#include <zc/async/async-io.h>
#include <zc/ztest/test.h>

#include "zc/unittests/tls/test-certificates.h"

namespace zc {
namespace {

using namespace tls_test;

// =======================================================================================

class ErrorNexus {
  // Helper class that wraps various promises such that if one throws an exception, they all do.

public:
  ErrorNexus() : ErrorNexus(zc::newPromiseAndFulfiller<void>()) {}

  template <typename T>
  zc::Promise<T> wrap(zc::Promise<T>&& promise) {
    return promise
        .catch_([this](zc::Exception&& e) -> zc::Promise<T> {
          fulfiller->reject(zc::cp(e));
          return zc::mv(e);
        })
        .exclusiveJoin(failurePromise.addBranch().then([]() -> T { ZC_UNREACHABLE; }));
  }

private:
  zc::ForkedPromise<void> failurePromise;
  zc::Own<zc::PromiseFulfiller<void>> fulfiller;

  ErrorNexus(zc::PromiseFulfillerPair<void> paf)
      : failurePromise(zc::mv(paf.promise).fork()), fulfiller(zc::mv(paf.fulfiller)) {}
};

struct TlsTest {
  zc::AsyncIoContext io = setupAsyncIo();
  TlsContext tlsClient;
  TlsContext tlsServer;

  TlsTest(TlsContext::Options clientOpts = defaultClient(),
          TlsContext::Options serverOpts = defaultServer())
      : tlsClient(zc::mv(clientOpts)), tlsServer(zc::mv(serverOpts)) {}

  static TlsContext::Options defaultServer() {
    static TlsKeypair keypair = {TlsPrivateKey(HOST_KEY),
                                 TlsCertificate(zc::str(VALID_CERT, INTERMEDIATE_CERT))};
    TlsContext::Options options;
    options.defaultKeypair = keypair;
    return options;
  }

  static TlsContext::Options defaultClient() {
    static TlsCertificate caCert(CA_CERT);
    TlsContext::Options options;
    options.useSystemTrustStore = false;
    options.trustedCertificates = zc::arrayPtr(&caCert, 1);
    return options;
  }

  Promise<void> writeToServer(AsyncIoStream& client) { return client.write("foo\x00"_zcb); }

  Promise<void> readFromClient(AsyncIoStream& server) {
    auto buf = heapArray<char>(4);

    auto readPromise = server.read(buf.begin(), buf.size());

    auto checkBuffer = [buf = zc::mv(buf)]() {
      ZC_ASSERT(zc::StringPtr(buf.begin(), buf.end() - 1) == zc::StringPtr("foo"));
    };

    return readPromise.then(zc::mv(checkBuffer));
  }

  void testConnection(AsyncIoStream& client, AsyncIoStream& server) {
    auto writePromise = writeToServer(client);
    auto readPromise = readFromClient(server);

    writePromise.wait(io.waitScope);
    readPromise.wait(io.waitScope);
  };
};

ZC_TEST("TLS basics") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(zc::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  test.testConnection(*client, *server);

  // Test clean shutdown.
  {
    auto eofPromise = server->readAllText();
    ZC_EXPECT(!eofPromise.poll(test.io.waitScope));
    client->shutdownWrite();
    ZC_ASSERT(eofPromise.poll(test.io.waitScope));
    ZC_EXPECT(eofPromise.wait(test.io.waitScope) == ""_zc);
  }

  // Test UNCLEAN shutdown in other direction.
  {
    auto eofPromise = client->readAllText();
    ZC_EXPECT(!eofPromise.poll(test.io.waitScope));
    { auto drop = zc::mv(server); }
    ZC_EXPECT(eofPromise.poll(test.io.waitScope));
    ZC_EXPECT_THROW(DISCONNECTED, eofPromise.wait(test.io.waitScope));
  }
}

ZC_TEST("TLS half-duplex") {
  // Test shutting down one direction of a connection but continuing to stream in the other
  // direction.

  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(zc::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  client->shutdownWrite();
  ZC_EXPECT(server->readAllText().wait(test.io.waitScope) == "");

  for (uint i = 0; i < 100; i++) {
    char buffer[7]{};
    auto writePromise = server->write("foobar"_zcb);
    auto readPromise = client->read(buffer, 6);
    writePromise.wait(test.io.waitScope);
    readPromise.wait(test.io.waitScope);
    buffer[6] = '\0';
    ZC_ASSERT(zc::StringPtr(buffer, 6) == "foobar");
  }

  server->shutdownWrite();
  ZC_EXPECT(client->readAllText().wait(test.io.waitScope) == "");
}

ZC_TEST("TLS peer identity") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto innerClientId = zc::LocalPeerIdentity::newInstance({});
  auto& innerClientIdRef = *innerClientId;
  auto clientPromise = e.wrap(test.tlsClient.wrapClient(
      zc::AuthenticatedStream{zc::mv(pipe.ends[0]), zc::mv(innerClientId)}, "example.com"));

  auto innerServerId = zc::LocalPeerIdentity::newInstance({});
  auto& innerServerIdRef = *innerServerId;
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(
      zc::AuthenticatedStream{zc::mv(pipe.ends[1]), zc::mv(innerServerId)}));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  {
    auto id = client.peerIdentity.downcast<TlsPeerIdentity>();
    ZC_ASSERT(id->hasCertificate());
    ZC_EXPECT(id->getCommonName() == "example.com");
    ZC_EXPECT(&id->getNetworkIdentity() == &innerClientIdRef);
    ZC_EXPECT(id->toString() == "example.com");
  }

  {
    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    ZC_EXPECT(!id->hasCertificate());
    ZC_EXPECT_THROW_RECOVERABLE_MESSAGE("client did not provide a certificate",
                                        id->getCommonName());
    ZC_EXPECT(&id->getNetworkIdentity() == &innerServerIdRef);
    ZC_EXPECT(id->toString() == "(anonymous client)");
  }

  test.testConnection(*client.stream, *server.stream);
}

ZC_TEST("TLS multiple messages") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(zc::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  auto writePromise = client->write("foo"_zcb).then([&]() { return client->write("bar"_zcb); });

  char buf[4]{};
  buf[3] = '\0';

  server->read(&buf, 3).wait(test.io.waitScope);
  ZC_ASSERT(zc::StringPtr(buf) == "foo");

  writePromise = writePromise.then([&]() { return client->write("baz"_zcb); });

  server->read(&buf, 3).wait(test.io.waitScope);
  ZC_ASSERT(zc::StringPtr(buf) == "bar");

  server->read(&buf, 3).wait(test.io.waitScope);
  ZC_ASSERT(zc::StringPtr(buf) == "baz");

  auto readPromise = server->read(&buf, 3);
  ZC_EXPECT(!readPromise.poll(test.io.waitScope));

  writePromise = writePromise.then([&]() { return client->write("qux"_zcb); });

  readPromise.wait(test.io.waitScope);
  ZC_ASSERT(zc::StringPtr(buf) == "qux");
}

ZC_TEST("TLS zero-sized write") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(zc::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  char buf[7]{};
  auto readPromise = server->read(&buf, 6);

  client->write(""_zcb).wait(test.io.waitScope);
  client->write("foo"_zcb).wait(test.io.waitScope);
  client->write(""_zcb).wait(test.io.waitScope);
  client->write("bar"_zcb).wait(test.io.waitScope);

  readPromise.wait(test.io.waitScope);
  buf[6] = '\0';

  ZC_ASSERT(zc::StringPtr(buf) == "foobar");
}

zc::Promise<void> writeN(zc::AsyncIoStream& stream, zc::StringPtr text, size_t count) {
  if (count == 0) return zc::READY_NOW;
  --count;
  return stream.write(text.asBytes()).then([&stream, text, count]() {
    return writeN(stream, text, count);
  });
}

zc::Promise<void> readN(zc::AsyncIoStream& stream, zc::StringPtr text, size_t count) {
  if (count == 0) return zc::READY_NOW;
  --count;
  auto buf = zc::heapString(text.size());
  auto promise = stream.read(buf.begin(), buf.size());
  return promise.then([&stream, text, buf = zc::mv(buf), count]() {
    ZC_ASSERT(buf == text, buf, text, count);
    return readN(stream, text, count);
  });
}

ZC_TEST("TLS full duplex") {
  TlsTest test;
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

#if _WIN32
  // On Windows we observe that `writeUp`, below, completes before the other end has started
  // reading, failing the `!writeUp.poll()` expectation. I guess Windows has big buffers. We can
  // fix this by requesting small buffers here. (Worth keeping in mind that Windows doesn't have
  // socketpairs, so `newTwoWayPipe()` is implemented in terms of loopback TCP, ugh.)
  uint small = 256;
  pipe.ends[0]->setsockopt(SOL_SOCKET, SO_SNDBUF, &small, sizeof(small));
  pipe.ends[0]->setsockopt(SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
#endif

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(zc::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  auto writeUp = writeN(*client, "foo", 10000);
  auto readDown = readN(*client, "bar", 10000);
#if !(_WIN32 && __clang__)
  // TODO(someday): work out why this expectation fails even with the above fix
  ZC_EXPECT(!writeUp.poll(test.io.waitScope));
#endif
  ZC_EXPECT(!readDown.poll(test.io.waitScope));

  auto writeDown = writeN(*server, "bar", 10000);
  auto readUp = readN(*server, "foo", 10000);

  readUp.wait(test.io.waitScope);
  readDown.wait(test.io.waitScope);
  writeUp.wait(test.io.waitScope);
  writeDown.wait(test.io.waitScope);
}

class TestSniCallback : public TlsSniCallback {
public:
  zc::Maybe<TlsKeypair> getKey(zc::StringPtr hostname) override {
    ++callCount;

    ZC_ASSERT(hostname == "example.com");
    return TlsKeypair{TlsPrivateKey(HOST_KEY),
                      TlsCertificate(zc::str(VALID_CERT, INTERMEDIATE_CERT))};
  }

  uint callCount = 0;
};

ZC_TEST("TLS SNI") {
  TlsContext::Options serverOptions;
  TestSniCallback callback;
  serverOptions.sniCallback = callback;

  TlsTest test(TlsTest::defaultClient(), zc::mv(serverOptions));
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(zc::mv(pipe.ends[1])));

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  test.testConnection(*client, *server);

  ZC_ASSERT(callback.callCount == 1);
}

void expectInvalidCert(zc::StringPtr hostname, TlsCertificate cert, zc::StringPtr message,
                       zc::Maybe<zc::StringPtr> altMessage = zc::none) {
  TlsKeypair keypair = {TlsPrivateKey(HOST_KEY), zc::mv(cert)};
  TlsContext::Options serverOpts;
  serverOpts.defaultKeypair = keypair;
  TlsTest test(TlsTest::defaultClient(), zc::mv(serverOpts));
  ErrorNexus e;

  auto pipe = test.io.provider->newTwoWayPipe();

  auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), hostname));
  auto serverPromise = e.wrap(test.tlsServer.wrapServer(zc::mv(pipe.ends[1])));

  clientPromise
      .then([](zc::Own<zc::AsyncOutputStream>) { ZC_FAIL_EXPECT("expected exception"); },
            [message, altMessage](zc::Exception&& e) {
              if (e.getDescription().contains(message)) { return; }

              ZC_IF_SOME(a, altMessage) {
                if (e.getDescription().contains(a)) { return; }
              }

              ZC_FAIL_EXPECT("exception didn't contain expected message", message,
                             altMessage.orDefault(nullptr), e);
            })
      .wait(test.io.waitScope);
}

ZC_TEST("TLS certificate validation") {
  // Where we've given two possible error texts below, it's because OpenSSL v1 produces the former
  // text while v3 produces the latter. Note that as of this writing, our Windows CI build claims
  // to be v3 but produces v1 text, for reasons I don't care to investigate.
  expectInvalidCert("wrong.com", TlsCertificate(zc::str(VALID_CERT, INTERMEDIATE_CERT)),
                    "Hostname mismatch"_zc, "hostname mismatch"_zc);
  expectInvalidCert("example.com", TlsCertificate(VALID_CERT),
                    "unable to get local issuer certificate"_zc);
  expectInvalidCert("example.com", TlsCertificate(zc::str(EXPIRED_CERT, INTERMEDIATE_CERT)),
                    "certificate has expired"_zc);
  expectInvalidCert("example.com", TlsCertificate(SELF_SIGNED_CERT), "self signed certificate"_zc,
                    "self-signed certificate"_zc);
}

// BoringSSL seems to print error messages differently.
#ifdef OPENSSL_IS_BORINGSSL
#define SSL_MESSAGE_DIFFERENT_IN_BORINGSSL(interesting, boring) boring
#else
#define SSL_MESSAGE_DIFFERENT_IN_BORINGSSL(interesting, boring) interesting
#endif

ZC_TEST("TLS client certificate verification") {
  enum class VerifyClients { YES, NO };
  auto makeServerOptionsForClient = [](const TlsContext::Options& clientOptions,
                                       VerifyClients verifyClients) {
    TlsContext::Options serverOptions = TlsTest::defaultServer();
    serverOptions.verifyClients = verifyClients == VerifyClients::YES;

    // Share the certs between the client and server.
    serverOptions.trustedCertificates = clientOptions.trustedCertificates;

    return serverOptions;
  };

  TlsKeypair selfSignedKeypair = {TlsPrivateKey(HOST_KEY), TlsCertificate(SELF_SIGNED_CERT)};
  TlsKeypair altKeypair = {
      TlsPrivateKey(HOST_KEY2),
      TlsCertificate(zc::str(VALID_CERT2, INTERMEDIATE_CERT)),
  };

  {
    // No certificate loaded in the client: fail
    auto clientOptions = TlsTest::defaultClient();
    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::YES);
    TlsTest test(zc::mv(clientOptions), zc::mv(serverOptions));

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com")
                             .then([](zc::Own<zc::AsyncIoStream> stream) {
                               auto promise = stream->readAllBytes();
                               return promise.attach(zc::mv(stream));
                             });
    auto serverPromise = test.tlsServer.wrapServer(zc::mv(pipe.ends[1]));

    ZC_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL("peer did not return a certificate",
                                           "PEER_DID_NOT_RETURN_A_CERTIFICATE"),
        serverPromise.ignoreResult().wait(test.io.waitScope));
    ZC_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL(
            "alert",   // "alert handshake failure" or "alert certificate required"
            "ALERT"),  // "ALERT_HANDSHAKE_FAILURE" or "ALERT_CERTIFICATE_REQUIRED"
        clientPromise.ignoreResult().wait(test.io.waitScope));
  }

  {
    // Self-signed certificate loaded in the client: fail
    auto clientOptions = TlsTest::defaultClient();
    clientOptions.defaultKeypair = selfSignedKeypair;

    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::YES);
    TlsTest test(zc::mv(clientOptions), zc::mv(serverOptions));

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com")
                             .then([](zc::Own<zc::AsyncIoStream> stream) {
                               auto promise = stream->readAllBytes();
                               return promise.attach(zc::mv(stream));
                             });
    auto serverPromise = test.tlsServer.wrapServer(zc::mv(pipe.ends[1]));

    ZC_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL("certificate verify failed",
                                           "CERTIFICATE_VERIFY_FAILED"),
        serverPromise.ignoreResult().wait(test.io.waitScope));
    ZC_EXPECT_THROW_RECOVERABLE_MESSAGE(
        SSL_MESSAGE_DIFFERENT_IN_BORINGSSL("alert unknown ca", "TLSV1_ALERT_UNKNOWN_CA"),
        clientPromise.ignoreResult().wait(test.io.waitScope));
  }

  {
    // Trusted certificate loaded in the client: success.
    auto clientOptions = TlsTest::defaultClient();
    clientOptions.defaultKeypair = altKeypair;

    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::YES);
    TlsTest test(zc::mv(clientOptions), zc::mv(serverOptions));

    ErrorNexus e;

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
    auto serverPromise = e.wrap(test.tlsServer.wrapServer(
        zc::AuthenticatedStream{zc::mv(pipe.ends[1]), zc::UnknownPeerIdentity::newInstance()}));

    auto client = clientPromise.wait(test.io.waitScope);
    auto server = serverPromise.wait(test.io.waitScope);

    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    ZC_ASSERT(id->hasCertificate());
    ZC_EXPECT(id->getCommonName() == "example.net");

    test.testConnection(*client, *server.stream);
  }

  {
    // If verifyClients is off, client certificate is ignored, even if trusted.
    auto clientOptions = TlsTest::defaultClient();
    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::NO);
    TlsTest test(zc::mv(clientOptions), zc::mv(serverOptions));

    ErrorNexus e;

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
    auto serverPromise = e.wrap(test.tlsServer.wrapServer(
        zc::AuthenticatedStream{zc::mv(pipe.ends[1]), zc::UnknownPeerIdentity::newInstance()}));

    auto client = clientPromise.wait(test.io.waitScope);
    auto server = serverPromise.wait(test.io.waitScope);

    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    ZC_EXPECT(!id->hasCertificate());
  }

  {
    // Non-trusted keys are ignored too (not errors).
    auto clientOptions = TlsTest::defaultClient();
    clientOptions.defaultKeypair = selfSignedKeypair;

    auto serverOptions = makeServerOptionsForClient(clientOptions, VerifyClients::NO);
    TlsTest test(zc::mv(clientOptions), zc::mv(serverOptions));

    ErrorNexus e;

    auto pipe = test.io.provider->newTwoWayPipe();

    auto clientPromise = e.wrap(test.tlsClient.wrapClient(zc::mv(pipe.ends[0]), "example.com"));
    auto serverPromise = e.wrap(test.tlsServer.wrapServer(
        zc::AuthenticatedStream{zc::mv(pipe.ends[1]), zc::UnknownPeerIdentity::newInstance()}));

    auto client = clientPromise.wait(test.io.waitScope);
    auto server = serverPromise.wait(test.io.waitScope);

    auto id = server.peerIdentity.downcast<TlsPeerIdentity>();
    ZC_EXPECT(!id->hasCertificate());
  }
}

class MockConnectionReceiver final : public ConnectionReceiver {
  // This connection receiver allows mocked async connection establishment without the network.

  struct ClientRequest {
    Maybe<Exception> maybeException;
    Own<PromiseFulfiller<Own<AsyncIoStream>>> clientFulfiller;
  };

public:
  MockConnectionReceiver(AsyncIoProvider& provider) : provider(provider) {}

  Promise<Own<AsyncIoStream>> accept() override { return acceptImpl(); }

  Promise<AuthenticatedStream> acceptAuthenticated() override {
    return acceptImpl().then([](auto stream) -> AuthenticatedStream {
      return {zc::mv(stream), LocalPeerIdentity::newInstance({})};
    });
  }

  uint getPort() override { return 0; }
  void getsockopt(int, int, void*, uint*) override {}
  void setsockopt(int, int, const void*, uint) override {}

  Promise<Own<AsyncIoStream>> connect() {
    // Mock a new successful connection to our receiver.
    return connectImpl();
  }

  Promise<void> badConnect() {
    // Mock a new failed connection to our receiver.
    return connectImpl(ZC_EXCEPTION(DISCONNECTED, "Pipes are leaky")).ignoreResult();
  }

private:
  Promise<Own<AsyncIoStream>> acceptImpl() {
    if (clientRequests.empty()) {
      ZC_ASSERT(!serverFulfiller);
      auto paf = newPromiseAndFulfiller<void>();
      serverFulfiller = zc::mv(paf.fulfiller);
      return paf.promise.then([this] { return acceptImpl(); });
    }

    // This is accepting in FILO order, it shouldn't matter in practice.
    auto request = zc::mv(clientRequests.back());
    clientRequests.removeLast();

    ZC_IF_SOME(exception, zc::mv(request.maybeException)) {
      request.clientFulfiller = nullptr;  // The other end had an issue, break the promise.
      return zc::mv(exception);
    } else {
      auto pipe = provider.newTwoWayPipe();
      request.clientFulfiller->fulfill(zc::mv(pipe.ends[0]));
      return zc::mv(pipe.ends[1]);
    }
  }

  Promise<Own<AsyncIoStream>> connectImpl(Maybe<Exception> maybeException = zc::none) {
    auto paf = newPromiseAndFulfiller<Own<AsyncIoStream>>();
    clientRequests.add(ClientRequest{zc::mv(maybeException), zc::mv(paf.fulfiller)});

    if (auto fulfiller = zc::mv(serverFulfiller)) { fulfiller->fulfill(); }

    return zc::mv(paf.promise);
  }

  AsyncIoProvider& provider;

  Own<PromiseFulfiller<void>> serverFulfiller;
  Vector<ClientRequest> clientRequests;
};

class TlsReceiverTest final : public TlsTest {
  // TlsReceiverTest augments TlsTest to test TlsConnectionReceiver.
public:
  TlsReceiverTest() : TlsTest() {
    auto baseReceiverPtr = zc::heap<MockConnectionReceiver>(*io.provider);
    baseReceiver = baseReceiverPtr.get();
    receiver = tlsServer.wrapPort(zc::mv(baseReceiverPtr));
  }

  TlsReceiverTest(TlsReceiverTest&&) = delete;
  TlsReceiverTest(const TlsReceiverTest&) = delete;
  TlsReceiverTest& operator=(TlsReceiverTest&&) = delete;
  TlsReceiverTest& operator=(const TlsReceiverTest&) = delete;

  Own<ConnectionReceiver> receiver;
  MockConnectionReceiver* baseReceiver;
};

ZC_TEST("TLS receiver basics") {
  TlsReceiverTest test;

  auto clientPromise = test.baseReceiver->connect().then(
      [&](auto stream) { return test.tlsClient.wrapClient(zc::mv(stream), "example.com"); });
  auto serverPromise = test.receiver->accept();

  auto client = clientPromise.wait(test.io.waitScope);
  auto server = serverPromise.wait(test.io.waitScope);

  test.testConnection(*client, *server);
}

ZC_TEST("TLS receiver experiences pre-TLS error") {
  TlsReceiverTest test;

  ZC_LOG(INFO, "Accepting before a bad connect");
  auto acceptPromise = test.receiver->accept();

  ZC_LOG(INFO, "Disappointing our server");
  auto connectPromise = test.baseReceiver->badConnect();

  // Can't use ZC_EXPECT_THROW_RECOVERABLE_MESSAGE because wait() that returns a value can't throw
  // recoverable exceptions. Can't use ZC_EXPECT_THROW_MESSAGE because non-recoverable exceptions
  // will fork() in -fno-exception which screws up our state.
  acceptPromise
      .then([](auto) { ZC_FAIL_EXPECT("expected exception"); },
            [](zc::Exception&& e) { ZC_EXPECT(e.getDescription() == "Pipes are leaky"); })
      .wait(test.io.waitScope);

  ZC_LOG(INFO, "Trying to load a promise after failure");
  test.receiver->accept()
      .then([](auto) { ZC_FAIL_EXPECT("expected exception"); },
            [](zc::Exception&& e) { ZC_EXPECT(e.getDescription() == "Pipes are leaky"); })
      .wait(test.io.waitScope);
}

ZC_TEST("TLS receiver accepts multiple clients") {
  TlsReceiverTest test;

  auto wrapClient = [&](auto stream) {
    return test.tlsClient.wrapClient(zc::mv(stream), "example.com");
  };

  auto writeToServer = [&](auto client) {
    return test.writeToServer(*client).attach(zc::mv(client));
  };

  auto readFromClient = [&](auto server) {
    return test.readFromClient(*server).attach(zc::mv(server));
  };

  ZC_LOG(INFO, "Requesting a bunch of client connects");
  constexpr auto kClientCount = 20;
  auto clientPromises = Vector<Promise<void>>();
  for (auto i = 0; i < kClientCount; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(zc::mv(clientPromise));
  }

  ZC_LOG(INFO, "Requesting and resolving a bunch of server accepts in sequence");
  for (auto i = 0; i < kClientCount; ++i) {
    // Resolve each receive in sequence like the Supervisor/Network.
    test.receiver->accept().then(readFromClient).wait(test.io.waitScope);
  }

  ZC_LOG(INFO, "Resolving all of our client connects in parallel");
  joinPromises(clientPromises.releaseAsArray()).wait(test.io.waitScope);

  ZC_LOG(INFO, "Requesting one last server accept that we'll never resolve");
  auto extraAcceptPromise = test.receiver->accept().then(readFromClient);
  ZC_EXPECT(!extraAcceptPromise.poll(test.io.waitScope));
}

ZC_TEST("TLS receiver does not stall on client that disconnects before ssl handshake") {
  TlsReceiverTest test;

  auto wrapClient = [&](auto stream) {
    return test.tlsClient.wrapClient(zc::mv(stream), "example.com");
  };

  auto writeToServer = [&](auto client) {
    return test.writeToServer(*client).attach(zc::mv(client));
  };

  auto readFromClient = [&](auto server) {
    return test.readFromClient(*server).attach(zc::mv(server));
  };

  constexpr auto kClientCount = 20;
  auto clientPromises = Vector<Promise<void>>();

  ZC_LOG(INFO, "Requesting the first batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(zc::mv(clientPromise));
  }

  ZC_LOG(INFO, "Requesting and resolving a client connect that hangs up before ssl connect");
  ZC_ASSERT(test.baseReceiver->connect().wait(test.io.waitScope));

  ZC_LOG(INFO, "Requesting the second batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(zc::mv(clientPromise));
  }

  ZC_LOG(INFO, "Requesting and resolving a bunch of server accepts in sequence");
  for (auto i = 0; i < kClientCount; ++i) {
    test.receiver->accept().then(readFromClient).wait(test.io.waitScope);
  }

  ZC_LOG(INFO, "Resolving all of our client connects in parallel");
  joinPromises(clientPromises.releaseAsArray()).wait(test.io.waitScope);

  ZC_LOG(INFO, "Requesting one last server accept that we'll never resolve");
  auto extraAcceptPromise = test.receiver->accept().then(readFromClient);
  ZC_EXPECT(!extraAcceptPromise.poll(test.io.waitScope));
}

ZC_TEST("TLS receiver does not stall on hung client") {
  TlsReceiverTest test;

  auto wrapClient = [&](auto stream) {
    return test.tlsClient.wrapClient(zc::mv(stream), "example.com");
  };

  auto writeToServer = [&](auto client) {
    return test.writeToServer(*client).attach(zc::mv(client));
  };

  auto readFromClient = [&](auto server) {
    return test.readFromClient(*server).attach(zc::mv(server));
  };

  constexpr auto kClientCount = 20;
  auto clientPromises = Vector<Promise<void>>();

  ZC_LOG(INFO, "Requesting the first batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(zc::mv(clientPromise));
  }

  ZC_LOG(INFO, "Requesting and resolving a client connect that never does ssl connect");
  auto hungClient = test.baseReceiver->connect().wait(test.io.waitScope);
  ZC_ASSERT(hungClient);

  ZC_LOG(INFO, "Requesting the second batch of client connects in parallel");
  for (auto i = 0; i < kClientCount / 2; ++i) {
    auto clientPromise = test.baseReceiver->connect().then(wrapClient).then(writeToServer);
    clientPromises.add(zc::mv(clientPromise));
  }

  ZC_LOG(INFO, "Requesting and resolving a bunch of server accepts in sequence");
  for (auto i = 0; i < kClientCount; ++i) {
    test.receiver->accept().then(readFromClient).wait(test.io.waitScope);
  }

  ZC_LOG(INFO, "Resolving all of our client connects in parallel");
  joinPromises(clientPromises.releaseAsArray()).wait(test.io.waitScope);

  ZC_LOG(INFO, "Releasing the hung client");
  hungClient = {};

  ZC_LOG(INFO, "Requesting one last server accept that we'll never resolve");
  auto extraAcceptPromise = test.receiver->accept().then(readFromClient);
  ZC_EXPECT(!extraAcceptPromise.poll(test.io.waitScope));
}

zc::Promise<void> expectRead(zc::AsyncInputStream& in, zc::StringPtr expected) {
  if (expected.size() == 0) return zc::READY_NOW;

  auto buffer = zc::heapArray<char>(expected.size());

  auto promise = in.tryRead(buffer.begin(), 1, buffer.size());
  return promise.then([&in, expected, buffer = zc::mv(buffer)](size_t amount) {
    if (amount == 0) { ZC_FAIL_ASSERT("expected data never sent", expected); }

    auto actual = buffer.first(amount);
    if (actual != expected.asBytes().first(amount)) {
      ZC_FAIL_ASSERT("data from stream doesn't match expected", expected, actual);
    }

    return expectRead(in, expected.slice(amount));
  });
}

zc::Promise<void> expectEnd(zc::AsyncInputStream& in) {
  static char buffer;

  auto promise = in.tryRead(&buffer, 1, 1);
  return promise.then([](size_t amount) { ZC_ASSERT(amount == 0, "expected EOF"); });
}

ZC_TEST("NetworkHttpClient connect with tlsStarter") {
  auto io = zc::setupAsyncIo();
  auto listener1 =
      io.provider->getNetwork().parseAddress("127.0.0.1", 0).wait(io.waitScope)->listen();

  auto acceptLoop ZC_UNUSED =
      listener1->accept()
          .then([](Own<zc::AsyncIoStream> stream) {
            return stream->pumpTo(*stream).attach(zc::mv(stream)).ignoreResult();
          })
          .eagerlyEvaluate(nullptr);

  HttpClientSettings clientSettings;
  zc::TimerImpl clientTimer(zc::origin<zc::TimePoint>());
  HttpHeaderTable headerTable;
  TlsContext tls;

  auto tlsNetwork = tls.wrapNetwork(io.provider->getNetwork());
  clientSettings.tlsContext = tls;
  auto client = newHttpClient(clientTimer, headerTable, io.provider->getNetwork(), *tlsNetwork,
                              clientSettings);
  zc::HttpConnectSettings httpConnectSettings = {false, zc::none};
  zc::TlsStarterCallback tlsStarter;
  httpConnectSettings.tlsStarter = tlsStarter;
  auto request = client->connect(zc::str("127.0.0.1:", listener1->getPort()),
                                 HttpHeaders(headerTable), httpConnectSettings);

  ZC_ASSERT(tlsStarter != zc::none);

  auto buf = zc::heapArray<char>(4);

  auto promises = zc::heapArrayBuilder<zc::Promise<void>>(2);
  promises.add(request.connection->write("hello"_zcb));
  promises.add(expectRead(*request.connection, "hello"_zc));
  zc::joinPromisesFailFast(promises.finish())
      .then([io = zc::mv(request.connection)]() mutable {
        io->shutdownWrite();
        return expectEnd(*io).attach(zc::mv(io));
      })
      .attach(zc::mv(listener1))
      .wait(io.waitScope);
}

#ifdef ZC_EXTERNAL_TESTS
ZC_TEST("TLS to capnproto.org") {
  zc::AsyncIoContext io = setupAsyncIo();
  TlsContext tls;

  auto network = tls.wrapNetwork(io.provider->getNetwork());
  auto addr = network->parseAddress("capnproto.org", 443).wait(io.waitScope);
  auto stream = addr->connect().wait(io.waitScope);

  zc::StringPtr request =
      "HEAD / HTTP/1.1\r\n"
      "Host: capnproto.org\r\n"
      "Connection: close\r\n"
      "User-Agent: capnp-test/0.6\r\n"
      "\r\n";

  stream->write(request.begin(), request.size()).wait(io.waitScope);

  char buffer[4096];
  size_t n = stream->tryRead(buffer, sizeof(buffer) - 1, sizeof(buffer) - 1).wait(io.waitScope);
  buffer[n] = '\0';
  zc::StringPtr response(buffer, n);

  ZC_ASSERT(response.startsWith("HTTP/1.1 200 OK\r\n"));
}
#endif

}  // namespace
}  // namespace zc

#endif  // ZC_HAS_OPENSSL
