// SPDX-License-Identifier: GPL-2.0-or-later
/* The JIT engine, in place of upstream's darwin/cpu/arm64/jit/engine_adapter.cpp.
 *
 * Upstream translates all code before its first run. On the console translated
 * code needs a request to another process before it can run (host/horizon/
 * executable_memory.cpp), 48 to 84 us, and most of what a short program runs, it
 * runs a few times only. So code begins in the interpreter, what turns out busy
 * goes to the JIT, and the interpreter goes on until the new code can run
 * (code_publisher.hpp).
 *
 * Android's own libraries have code that was made ahead of time (ahead_code.hpp),
 * which needs none of this. The interpreter enters it before it interprets, and
 * leaves it where that code ends. What runs there does not count as busy, so the
 * JIT does not translate it again; what was busy before the code was there, or is
 * too short to be worth an entry, stays with the JIT.
 *
 * Both engines keep the guest's whole state in CpuState and see changes of guest
 * code through the address space's own counters, so they can take turns within
 * one guest entry. What must hold at a change:
 *   - an engine ends its run before the other begins one (end_execution puts
 *     what it holds in host registers back);
 *   - no exclusive monitor is open: each engine has its own account of it. A
 *     change waits for the store-exclusive. */
#include "cpu/arm64/engine_adapters.hpp"
#include "host/port/marks.hpp"

#include "cpu/arm64/aot/aot_runtime.hpp"
#include "cpu/arm64/engine_execution.hpp"
#include "cpu/arm64/gadgets/executor.hpp"
#include "cpu/arm64/jit/a32/a32_loop.hpp"
#include "cpu/arm64/jit/jit_cache_geometry.hpp"
#include "cpu/arm64/jit/jit_executor.hpp"
#include "cpu/arm64/jit/jit_executor_pool.hpp"
#include "host/port/ahead_code.hpp"
#include "host/port/tiering.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <memory>
#include <optional>

namespace uml::cpu::arm64::detail {
namespace {

/* From starts of Android on the Linux host with the console's cost of a request
 * imitated. Before code was published in the background it was 16384. Less than
 * this interprets little less and translates far more. */
std::atomic<std::uint32_t> compile_after{4096};
std::atomic<std::uint64_t> interpreted_total;
std::atomic<std::uint64_t> translated_total;
std::atomic<std::uint64_t> ahead_total;
std::atomic<std::uint64_t> nanoseconds_total;

/* How much has been run from each place in the guest's code. A place that meets
 * another's entry wears it down before it takes it over, so the entries of
 * processes that are gone go too. */
class BusyCode final {
public:
	struct Place final {
		std::uint32_t tag{};
		std::uint32_t weight{};
	};

	struct Lookup final {
		Place *place{};
		std::uint32_t tag{};

		[[nodiscard]] bool busy(std::uint32_t threshold) const noexcept
		{
			return place->tag == tag && place->weight >= threshold;
		}

		void look_again_later(std::uint32_t threshold) const noexcept
		{
			constexpr std::uint32_t pause = 1024;
			if (place->tag == tag)
				place->weight = threshold - std::min(threshold / 2U, pause);
		}

		void add(std::uint32_t weight, std::uint32_t most) const noexcept
		{
			if (place->tag == tag)
				place->weight = std::min(place->weight + weight, most);
			else if (place->weight <= weight)
				*place = {tag, weight};
			else
				place->weight -= weight;
		}
	};

	[[nodiscard]] Lookup find(
		std::uint64_t pc, unsigned long generation) noexcept
	{
		std::uint64_t hash =
			(pc >> 2U) ^ (std::uint64_t{generation} << 46U) ^ generation;
		hash *= 0x9e37'79b9'7f4a'7c15U;
		hash ^= hash >> 32U;
		hash *= 0xd6e8'feb8'6659'fd93U;
		return {&places_[hash >> (64U - bits)],
			static_cast<std::uint32_t>(hash) | 1U};
	}

private:
	static constexpr unsigned bits = 17;
	std::array<Place, std::size_t{1} << bits> places_{};
};

/* The two executors behind the interface that run_translated() drives. */
class TieredExecutor final {
public:
	explicit TieredExecutor(EngineConfiguration configuration)
		: gadgets_{gadgets::BuildOptions{
			.host_capabilities = configuration.host_capabilities,
		}}
	{
	}

	/* The JIT for the entry that is about to begin: this one, or one of the
	 * session's pool when the entry first needs it. */
	void set_jit(JitExecutor *standalone, JitExecutorPoolSessionToken session)
	{
		jit_ = standalone;
		session_ = session;
	}

	/* The end of the entry, however it went. */
	void finish_entry() noexcept
	{
		interpreted_total.fetch_add(executed_[0], std::memory_order_relaxed);
		translated_total.fetch_add(executed_[1], std::memory_order_relaxed);
		ahead_total.fetch_add(executed_[2], std::memory_order_relaxed);
		executed_ = {};
		borrowed_.reset();
		if (session_ != 0)
			jit_ = nullptr;
	}

	[[nodiscard]] bool is_long_aarch32(const ExecutionRequest &request) noexcept
	{
		if (compile_after.load(std::memory_order_relaxed) == 0)
			return true;
		return aarch32_program(request.generation).instructions >=
			aarch32_compile_after;
	}

	[[nodiscard]] ExecutionResult interpret_aarch32(ExecutionRequest &request)
	{
		const auto result = run_translated_aarch32_blocks(gadgets_, request);
		interpreted_total.fetch_add(
			result.retired_instructions, std::memory_order_relaxed);
		aarch32_program(request.generation).instructions +=
			result.retired_instructions;
		return result;
	}

	[[nodiscard]] ::uml::memory::Tlb &table_for(unsigned long generation)
	{
		return gadgets_.table_for(generation);
	}

	[[nodiscard]] bool begin_execution(unsigned long generation,
		std::uint64_t pc)
	{
		single_step_ = false;
		return begin(wants_jit(busy_.find(pc, generation)), generation, pc);
	}

	void end_execution() noexcept
	{
		if (!open_)
			return;
		open_ = false;
		if (compiled_)
			jit_->end_execution();
		else
			gadgets_.end_execution();
	}

	void set_single_step(bool enabled) noexcept
	{
		single_step_ = enabled;
		gadgets_.set_single_step(enabled);
		if (jit_ != nullptr)
			jit_->set_single_step(enabled);
	}

	[[nodiscard]] EngineEvent run_block(CpuState &cpu,
		::uml::memory::StaticGuestMemory &memory, unsigned long generation,
		std::size_t &executed)
	{
		executed = 0;
		ouncarium::count(ouncarium::Count::dispatches);
		const auto code = busy_.find(cpu.pc, generation);
		const bool compiled = wants_jit(code);
		if (compiled == compiled_) {
			held_back_ = 0;
		} else if (may_change(cpu)) {
			end_execution();
			cpu.clear_exclusive_monitor();
			if (!begin(compiled, generation, cpu.pc))
				return EngineEvent::fatal;
		}
		/* One instruction at a time is not worth translating, so then there
		 * is no other engine to go on with. */
		if (compiled_)
			jit_->set_new_code(
				compile_after.load(std::memory_order_relaxed) == 0 ?
					JitExecutor::NewCode::never :
				single_step_ ?
					JitExecutor::NewCode::waits :
					JitExecutor::NewCode::leaves);
		auto event = EngineEvent::continued;
		if (compiled_) {
			const ouncarium::Now now{ouncarium::Doing::dispatching};
			event = jit_->run_block(cpu, memory, generation, executed);
		} else if (!single_step_ && ouncarium::ahead_code_ready()) {
			const auto entries = aot::entries_on_this_thread;
			event = gadgets_.run_aot_block(cpu, memory, generation, executed);
			if (aot::entries_on_this_thread != entries) {
				executed_[2] += executed;
				return event;
			}
		} else {
			event = gadgets_.run_block(cpu, memory, generation, executed);
		}
		if (compiled_ && jit_->code_left()) {
			/* The code is on its way. Until it is there, the interpreter runs
			 * this place, and looks for the code now and then. */
			end_execution();
			/* It may be the store of an exclusive pair that began in the JIT.
			 * It fails, and the interpreter does the pair again. */
			cpu.clear_exclusive_monitor();
			if (!begin(false, generation, cpu.pc))
				return EngineEvent::fatal;
			event = gadgets_.run_block(cpu, memory, generation, executed);
			code.look_again_later(
				compile_after.load(std::memory_order_relaxed));
		}
		executed_[compiled_ ? 1 : 0] += executed;
		/* A run costs something besides its instructions. */
		constexpr std::uint32_t entry_cost = 128;
		const auto threshold = compile_after.load(std::memory_order_relaxed);
		code.add(static_cast<std::uint32_t>(executed) + entry_cost,
			2U * threshold);
		return event;
	}

	[[nodiscard]] bool preempted() const noexcept
	{
		return compiled_ ? jit_->preempted() : gadgets_.preempted();
	}
	[[nodiscard]] bool renewal_pending(const CpuState &cpu) const noexcept
	{
		return compiled_ ? detail::renewal_pending(*jit_, cpu) :
			detail::renewal_pending(gadgets_, cpu);
	}
	[[nodiscard]] std::uint64_t fault_address() const noexcept
	{
		return compiled_ ? jit_->fault_address() : gadgets_.fault_address();
	}
	[[nodiscard]] ::uml::memory::Access fault_access() const noexcept
	{
		return compiled_ ? jit_->fault_access() : gadgets_.fault_access();
	}
	[[nodiscard]] bool fault_alignment() const noexcept
	{
		return compiled_ ? jit_->fault_alignment() :
			gadgets_.fault_alignment();
	}
	[[nodiscard]] std::uint32_t floating_point_syndrome() const noexcept
	{
		return compiled_ ? jit_->floating_point_syndrome() :
			gadgets_.floating_point_syndrome();
	}

private:
	[[nodiscard]] bool wants_jit(const BusyCode::Lookup &code) noexcept
	{
		const auto threshold = compile_after.load(std::memory_order_relaxed);
		if (threshold == 0)
			return true;
		/* One instruction at a time is not worth translating. */
		if (single_step_)
			return false;
		return code.busy(threshold);
	}

	[[nodiscard]] static bool monitor_open(const CpuState &cpu) noexcept
	{
		return cpu.exclusive_size != 0 || cpu.exclusive_key != 0;
	}

	/* An open monitor holds the change back, or a load-exclusive in one engine
	 * and its store-exclusive in the other would fail for ever. A program may
	 * leave a monitor open and go on, so not for long. */
	[[nodiscard]] bool may_change(const CpuState &cpu) noexcept
	{
		constexpr unsigned patience = 64;
		if (!monitor_open(cpu) ||
		    ++held_back_ >= patience) {
			held_back_ = 0;
			return true;
		}
		return false;
	}

	[[nodiscard]] bool begin(
		bool compiled, unsigned long generation, std::uint64_t pc)
	{
		if (compiled && jit_ == nullptr) {
			borrowed_.emplace(borrow_jit_executor(session_, preferred_slot_));
			if (!*borrowed_)
				return false;
			preferred_slot_ = borrowed_->slot();
			jit_ = &borrowed_->executor();
		}
		if (compiled) {
			jit_->set_single_step(single_step_);
			jit_->use_table(gadgets_.table_for(generation));
		}
		compiled_ = compiled;
		open_ = compiled ? jit_->begin_execution(generation, pc) :
			gadgets_.begin_execution(generation, pc);
		return open_;
	}

	/* How much each of the last 32-bit programs has run on this CPU. */
	struct Aarch32Program final {
		unsigned long generation{};
		std::uint64_t instructions{};
	};
	static constexpr std::uint64_t aarch32_compile_after = 50'000'000;

	[[nodiscard]] Aarch32Program &aarch32_program(
		unsigned long generation) noexcept
	{
		auto &program = aarch32_[generation % aarch32_.size()];
		if (program.generation != generation)
			program = {generation, 0};
		return program;
	}

	std::array<Aarch32Program, 16> aarch32_{};
	gadgets::GadgetExecutor gadgets_;
	JitExecutor *jit_{};
	JitExecutorPoolSessionToken session_{};
	std::optional<JitExecutorPoolBorrow> borrowed_;
	unsigned preferred_slot_{maximum_jit_cache_executors};
	unsigned held_back_{};
	/* In this entry: interpreted, translated, made ahead of time. */
	std::array<std::uint64_t, 3> executed_{};
	bool open_{};
	/* Which of the two has the run, or had the last one. */
	bool compiled_{};
	bool single_step_{};
	BusyCode busy_;
};

/* Linux ends the guest's program then, and does not know the reason. */
void say_failure(const char *what) noexcept
{
	static std::atomic<unsigned> said;
	if (said.fetch_add(1, std::memory_order_relaxed) < 16)
		(void)std::fprintf(stderr, "engine: a program cannot go on: %s\n", what);
}

class TieredEngine final : public CpuEngine {
public:
	explicit TieredEngine(EngineConfiguration configuration)
		: options_{configuration}, session_{active_jit_executor_pool_session()},
		  tiers_{configuration}
	{
		if (session_ != 0) {
			pool_configuration_admitted_ =
				bind_jit_executor_pool_configuration(session_, options_);
		} else {
			standalone_ = std::make_unique<JitExecutor>(options_);
		}
	}

	[[nodiscard]] EngineKind kind() const noexcept override
	{
		return EngineKind::jit;
	}

	[[nodiscard]] ExecutionResult run(ExecutionRequest &request) noexcept override
	{
		if (!native_jit_available() ||
		    (session_ != 0 && !pool_configuration_admitted_))
			return {.reason = ExitReason::fatal};
		const ouncarium::Now now{ouncarium::Doing::engine};
		const auto started = std::chrono::steady_clock::now();
		tiers_.set_jit(standalone_.get(), session_);
		ExecutionResult result{.reason = ExitReason::fatal};
		try {
			result = run_translated(tiers_, request);
		} catch (const std::exception &error) {
			say_failure(error.what());
		} catch (...) {
			say_failure("an exception");
		}
		tiers_.finish_entry();
		nanoseconds_total.fetch_add(
			static_cast<std::uint64_t>(
				std::chrono::nanoseconds{
					std::chrono::steady_clock::now() - started}
					.count()),
			std::memory_order_relaxed);
		return result;
	}

	/* 32-bit programs have no engine for each piece of code. A program begins
	 * in the interpreter, and one that goes on for long moves to the JIT. */
	[[nodiscard]] ExecutionResult run_aarch32(
		ExecutionRequest &request) noexcept override
	{
		if (!native_jit_available() ||
		    (session_ != 0 && !pool_configuration_admitted_))
			return {.reason = ExitReason::fatal};
		try {
			if (!tiers_.is_long_aarch32(request))
				return tiers_.interpret_aarch32(request);
			if (session_ == 0) {
				standalone_->use_table(tiers_.table_for(request.generation));
				return jit::a32::run_a32_loop(*standalone_, request);
			}
			auto borrowed = borrow_jit_executor(session_, preferred_slot_);
			if (!borrowed)
				return {.reason = ExitReason::fatal};
			preferred_slot_ = borrowed.slot();
			borrowed.executor().use_table(tiers_.table_for(request.generation));
			return jit::a32::run_a32_loop(borrowed.executor(), request);
		} catch (const std::exception &error) {
			say_failure(error.what());
			return {.reason = ExitReason::fatal};
		} catch (...) {
			return {.reason = ExitReason::fatal};
		}
	}

private:
	JitExecutorOptions options_;
	JitExecutorPoolSessionToken session_{};
	std::unique_ptr<JitExecutor> standalone_;
	unsigned preferred_slot_{maximum_jit_cache_executors};
	bool pool_configuration_admitted_{};
	TieredExecutor tiers_;
};

} // namespace

std::unique_ptr<CpuEngine> make_jit_engine(EngineConfiguration configuration)
{
	return std::make_unique<TieredEngine>(configuration);
}

bool native_jit_engine_available() noexcept
{
	return native_jit_available();
}

} // namespace uml::cpu::arm64::detail

namespace ouncarium {

void set_compile_after(std::size_t instructions) noexcept
{
	constexpr std::size_t most = std::size_t{1} << 28;
	uml::cpu::arm64::detail::compile_after.store(
		static_cast<std::uint32_t>(std::min(instructions, most)),
		std::memory_order_relaxed);
}

EngineUse engine_use() noexcept
{
	using namespace uml::cpu::arm64::detail;
	return {
		.interpreted = interpreted_total.load(std::memory_order_relaxed),
		.translated = translated_total.load(std::memory_order_relaxed),
		.ahead = ahead_total.load(std::memory_order_relaxed),
		.seconds = static_cast<double>(nanoseconds_total.load(
			std::memory_order_relaxed)) / 1e9,
	};
}

} // namespace ouncarium
