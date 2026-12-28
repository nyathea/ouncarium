// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/adb/key.hpp"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <utility>
#include <vector>

namespace ouncarium::adb {
namespace {

__extension__ using Wide = unsigned __int128;
using Words = std::vector<std::uint64_t>;
constexpr std::uint64_t public_exponent = 65537;
constexpr std::size_t prime_words = 16, key_words = 32;

/* a -= b; returns what is missing. */
std::uint64_t subtract(std::span<std::uint64_t> a, std::span<const std::uint64_t> b)
{
	std::uint64_t missing = 0;
	for (std::size_t i = 0; i < a.size(); ++i) {
		const Wide value = static_cast<Wide>(a[i]) - (i < b.size() ? b[i] : 0) - missing;
		a[i] = static_cast<std::uint64_t>(value);
		missing = static_cast<std::uint64_t>(value >> 64U) & 1U;
	}
	return missing;
}

std::uint64_t remainder(std::span<const std::uint64_t> a, std::uint64_t by)
{
	std::uint64_t rest = 0;
	for (auto i = a.size(); i-- > 0;)
		rest = static_cast<std::uint64_t>((static_cast<Wide>(rest) << 64U | a[i]) % by);
	return rest;
}

/* Arithmetic modulo an odd number, with every number multiplied by 2^(64 words). */
class Modulus final {
public:
	explicit Modulus(std::span<const std::uint64_t> modulus)
		: modulus_{modulus.begin(), modulus.end()}
	{
		std::uint64_t inverse = 1;
		for (int i = 0; i < 6; ++i)
			inverse *= 2 - modulus_[0] * inverse;
		inverse_ = -inverse;
		/* 2^(128 words) by doubling from 1. */
		square_.assign(modulus_.size(), 0);
		square_[0] = 1;
		for (std::size_t i = 0; i < modulus_.size() * 128; ++i) {
			const bool carried = double_(square_);
			Words less = square_;
			if (subtract(less, modulus_) == 0 || carried)
				square_ = less;
		}
	}
	[[nodiscard]] Words multiply(const Words &a, const Words &b) const
	{
		const auto size = modulus_.size();
		Words t(size + 2);
		for (std::size_t i = 0; i < size; ++i) {
			std::uint64_t carry = 0;
			for (std::size_t j = 0; j < size; ++j)
				carry = step(t[j], a[j], b[i], carry);
			Wide top = static_cast<Wide>(t[size]) + carry;
			t[size] = static_cast<std::uint64_t>(top);
			t[size + 1] = static_cast<std::uint64_t>(top >> 64U);
			const std::uint64_t factor = t[0] * inverse_;
			carry = 0;
			for (std::size_t j = 0; j < size; ++j)
				carry = step(t[j], modulus_[j], factor, carry);
			top = static_cast<Wide>(t[size]) + carry;
			t[size] = static_cast<std::uint64_t>(top);
			t[size + 1] += static_cast<std::uint64_t>(top >> 64U);
			std::copy(t.begin() + 1, t.end(), t.begin());
			t[size + 1] = 0;
		}
		Words result(t.begin(), t.begin() + static_cast<std::ptrdiff_t>(size));
		Words less = result;
		if (subtract(less, modulus_) == 0 || t[size] != 0)
			return less;
		return result;
	}
	[[nodiscard]] Words one() const
	{
		Words number(modulus_.size());
		number[0] = 1;
		return enter(number);
	}
	[[nodiscard]] Words enter(const Words &a) const { return multiply(a, square_); }
	[[nodiscard]] Words leave(const Words &a) const
	{
		Words number(modulus_.size());
		number[0] = 1;
		return multiply(a, number);
	}
	/* `a` is in here already, and so is the result. */
	[[nodiscard]] Words power(const Words &a, std::span<const std::uint64_t> exponent) const
	{
		Words result = one();
		for (auto i = exponent.size() * 64; i-- > 0;) {
			result = multiply(result, result);
			const Words more = multiply(result, a);
			if ((exponent[i / 64] >> i % 64 & 1U) != 0)
				result = more;
		}
		return result;
	}
	[[nodiscard]] const Words &square() const { return square_; }

private:
	static bool double_(Words &a)
	{
		std::uint64_t carry = 0;
		for (auto &word : a)
			carry = std::exchange(word, word << 1U | carry) >> 63U;
		return carry != 0;
	}
	/* to += a * b + carry, and returns what does not fit. */
	static std::uint64_t step(std::uint64_t &to, std::uint64_t a, std::uint64_t b,
		std::uint64_t carry)
	{
		const Wide value = static_cast<Wide>(a) * b + to + carry;
		to = static_cast<std::uint64_t>(value);
		return static_cast<std::uint64_t>(value >> 64U);
	}

	Words modulus_, square_;
	std::uint64_t inverse_{};
};

/* Miller and Rabin's test, for a random number: with 8 rounds the chance of a mistake is
 * far below 2^-100 at this size. */
bool is_prime(const Words &number, const Random &random)
{
	const Modulus modulus{number};
	Words odd = number;
	odd[0] &= ~std::uint64_t{1};
	const Words one = modulus.one();
	Words minus_one = number;
	(void)subtract(minus_one, one);
	unsigned halves = 0;
	do {
		for (std::size_t i = 0; i < odd.size(); ++i)
			odd[i] = odd[i] >> 1U | (i + 1 < odd.size() ? odd[i + 1] << 63U : 0);
		++halves;
	} while ((odd[0] & 1U) == 0);
	for (int round = 0; round < 8; ++round) {
		Words base(number.size());
		random(std::as_writable_bytes(std::span{base}));
		base.back() >>= 1U;
		Words value = modulus.power(modulus.enter(base), odd);
		if (value == one || value == minus_one)
			continue;
		bool good = false;
		for (unsigned i = 1; i < halves && !good; ++i) {
			value = modulus.multiply(value, value);
			good = value == minus_one;
		}
		if (!good)
			return false;
	}
	return true;
}

Words make_prime(const Random &random)
{
	static const std::vector<std::uint64_t> small = [] {
		std::vector<std::uint64_t> primes;
		for (std::uint64_t i = 3; i < 8000; i += 2)
			if (std::ranges::none_of(primes, [i](auto p) { return i % p == 0; }))
				primes.push_back(i);
		return primes;
	}();
	for (;;) {
		Words number(prime_words);
		random(std::as_writable_bytes(std::span{number}));
		/* So the product of two has all of its bits. */
		number.back() |= std::uint64_t{3} << 62U;
		number[0] |= 1U;
		if (std::ranges::any_of(small, [&](auto p) { return remainder(number, p) == 0; }) ||
		    remainder(number, public_exponent) == 1 || !is_prime(number, random))
			continue;
		return number;
	}
}

} // namespace

Key::Key(const Random &random)
{
	Words p = make_prime(random), q = make_prime(random);
	while (p == q)
		q = make_prime(random);
	const auto product = [](const Words &a, const Words &b) {
		Number result{};
		for (std::size_t i = 0; i < a.size(); ++i) {
			std::uint64_t carry = 0;
			for (std::size_t j = 0; j < b.size(); ++j) {
				const Wide value = static_cast<Wide>(a[i]) * b[j] + result[i + j] + carry;
				result[i + j] = static_cast<std::uint64_t>(value);
				carry = static_cast<std::uint64_t>(value >> 64U);
			}
			result[i + b.size()] = carry;
		}
		return result;
	};
	modulus_ = product(p, q);
	--p[0];
	--q[0];
	const Number rest = product(p, q);
	/* The private exponent is (rest * k + 1) / e, for the k that leaves nothing over. */
	const auto left = remainder(rest, public_exponent);
	std::uint64_t k = 1;
	while ((left * k + 1) % public_exponent != 0)
		++k;
	std::array<std::uint64_t, key_words + 1> large{};
	std::uint64_t carry = 1;
	for (std::size_t i = 0; i < key_words; ++i) {
		const Wide value = static_cast<Wide>(rest[i]) * k + carry;
		large[i] = static_cast<std::uint64_t>(value);
		carry = static_cast<std::uint64_t>(value >> 64U);
	}
	large[key_words] = carry;
	std::uint64_t over = 0;
	for (auto i = large.size(); i-- > 0;) {
		const Wide value = static_cast<Wide>(over) << 64U | large[i];
		over = static_cast<std::uint64_t>(value % public_exponent);
		if (i < key_words)
			exponent_[i] = static_cast<std::uint64_t>(value / public_exponent);
	}
}

Key::~Key()
{
	volatile std::uint64_t *const words = exponent_.data();
	for (std::size_t i = 0; i < exponent_.size(); ++i)
		words[i] = 0;
}

std::string Key::sign(std::span<const std::byte, 20> token) const
{
	constexpr std::array<std::uint8_t, 15> is_sha1{0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b,
		0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
	std::array<std::uint8_t, 256> block;
	block.fill(0xff);
	block[0] = 0;
	block[1] = 1;
	const auto end = block.end() - 20;
	end[-16] = 0;
	std::ranges::copy(is_sha1, end - 15);
	std::memcpy(&*end, token.data(), token.size());
	/* The number's bytes, from the last to the first. */
	std::ranges::reverse(block);
	Words number(key_words);
	std::memcpy(number.data(), block.data(), block.size());
	const Modulus modulus{modulus_};
	number = modulus.leave(modulus.power(modulus.enter(number), exponent_));
	std::string signature(block.size(), '\0');
	std::memcpy(signature.data(), number.data(), signature.size());
	std::ranges::reverse(signature);
	return signature;
}

std::string Key::public_text() const
{
	struct {
		std::uint32_t words, inverse;
		std::array<std::uint64_t, key_words> modulus, square;
		std::uint32_t exponent;
	} __attribute__((packed)) key{64, 0, modulus_, {}, public_exponent};
	std::uint32_t inverse = 1;
	const auto low = static_cast<std::uint32_t>(modulus_[0]);
	for (int i = 0; i < 5; ++i)
		inverse *= 2 - low * inverse;
	key.inverse = -inverse;
	const Modulus modulus{modulus_};
	const Words square = modulus.square();
	std::memcpy(reinterpret_cast<char *>(&key) + 8 + 256, square.data(), 256);
	static_assert(sizeof(key) == 524);
	const std::string_view letters =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const auto *const bytes = reinterpret_cast<const std::uint8_t *>(&key);
	std::string text;
	for (std::size_t i = 0; i < sizeof(key); i += 3) {
		const auto have = std::min<std::size_t>(3, sizeof(key) - i);
		std::uint32_t three = 0;
		for (std::size_t j = 0; j < 3; ++j)
			three = three << 8U | (j < have ? bytes[i + j] : 0U);
		for (std::size_t j = 0; j < 4; ++j)
			text += j <= have ? letters[three >> (18 - 6 * j) & 63U] : '=';
	}
	return text;
}

} // namespace ouncarium::adb
