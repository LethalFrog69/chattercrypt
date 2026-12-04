#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

CXX="${CXX:-}"
if [[ -z "$CXX" ]]; then
    if command -v clang++ >/dev/null 2>&1; then
        CXX="clang++"
    elif command -v g++ >/dev/null 2>&1; then
        CXX="g++"
    else
        echo "Error: neither clang++ nor g++ found in PATH" >&2
        exit 1
    fi
fi

CRYPTO_DIR=".pio/libdeps/chatter2/Crypto"
if [[ ! -d "$CRYPTO_DIR" ]]; then
    echo "Error: $CRYPTO_DIR not found. Run 'pio run -e chatter2' first." >&2
    exit 1
fi

BUILD_DIR=".pio/host_tests"
mkdir -p "$BUILD_DIR"

CXXFLAGS=(
    -std=gnu++17
    -O2
    -Wall
    -Wextra
    -DUNIT_TEST_HOST=1
    -Itest/mocks
    -Itest/mocks/unity_standalone
    -Iinclude
    -Isrc
    "-I$CRYPTO_DIR"
)

SRC_FILES=(
    src/AppSettings.cpp
    src/Security/ChatterCrypto.cpp
    src/Security/DiscoveryBeacon.cpp
    src/Security/PeerKeyStore.cpp
    src/Security/PairingManager.cpp
    src/Security/ReliableTransport.cpp
    src/Storage/EncryptedChatStore.cpp
    src/Hardware/T9Keypad.cpp
)

CRYPTO_FILES=(
    "$CRYPTO_DIR/AuthenticatedCipher.cpp"
    "$CRYPTO_DIR/BigNumberUtil.cpp"
    "$CRYPTO_DIR/ChaCha.cpp"
    "$CRYPTO_DIR/ChaChaPoly.cpp"
    "$CRYPTO_DIR/Cipher.cpp"
    "$CRYPTO_DIR/Crypto.cpp"
    "$CRYPTO_DIR/Curve25519.cpp"
    "$CRYPTO_DIR/Ed25519.cpp"
    "$CRYPTO_DIR/Hash.cpp"
    "$CRYPTO_DIR/Poly1305.cpp"
    "$CRYPTO_DIR/RNG.cpp"
    "$CRYPTO_DIR/SHA256.cpp"
    "$CRYPTO_DIR/SHA512.cpp"
)

echo "Compiling shared objects with $CXX..."
OBJ_FILES=()
for f in "${SRC_FILES[@]}" "${CRYPTO_FILES[@]}"; do
    obj="$BUILD_DIR/$(basename "${f%.cpp}").o"
    if [[ "$f" == "$CRYPTO_DIR/"* ]]; then
        "$CXX" -std=gnu++17 -O2 -Itest/mocks "-I$CRYPTO_DIR" -c "$f" -o "$obj"
    else
        "$CXX" "${CXXFLAGS[@]}" -c "$f" -o "$obj"
    fi
    OBJ_FILES+=("$obj")
done

SUITES=(
    test/test_crypto/test_crypto.cpp
    test/test_keystore/test_keystore.cpp
    test/test_pairing/test_pairing.cpp
    test/test_transport/test_transport.cpp
    test/test_storage_ui/test_storage_ui.cpp
)

FAILED=0
for suite in "${SUITES[@]}"; do
    name="$(basename "${suite%.cpp}")"
    bin="$BUILD_DIR/$name"
    echo ""
    echo "=== Running $name ==="
    "$CXX" "${CXXFLAGS[@]}" "$suite" "${OBJ_FILES[@]}" -o "$bin"
    if ! "$bin"; then
        FAILED=1
    fi
done

echo ""
if [[ "$FAILED" -ne 0 ]]; then
    echo "HOST UNIT TESTS FAILED" >&2
    exit 1
fi
echo "ALL HOST UNIT TEST SUITES PASSED"
