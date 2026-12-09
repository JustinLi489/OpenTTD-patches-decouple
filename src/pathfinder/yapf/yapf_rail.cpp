/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file yapf_rail.cpp The rail pathfinding. */

#include "../../stdafx.h"

#include "yapf.hpp"
#include "yapf_cache.h"
#include "yapf_node_rail.hpp"
#include "yapf_costrail.hpp"
#include "yapf_destrail.hpp"
#include "../../viewport_func.h"
#include "../../newgrf_station.h"
#include "../../tracerestrict.h"
#include "../../debug.h"
#include "../../misc/dbg_helpers.h"
#include "../../couple_group.h"
#include "../../pbs.h"
#include "../../rail_map.h" // R3R (KI-504 探针): GetRailReservationTrackBits, to log the reservation already on a tile
#include "../../date_func.h" // R3R (第 246 轮): _tick_counter, for the synchronized couple-scan throttle
#include <map> // R3R (KI-190): per-vehicle couple scan throttle state
#include <cstdio> // R3R (第 572 轮续四, KI-795): probe log writer
#include <string>

#include "../../safeguards.h"

#if defined(UNIX) && defined(__GLIBC__)
#include <unistd.h>
#endif

/* R3R (第 346 轮续, KI-516): "挂接路径已经算出来了，但被第三方车占位否决"这一情形。
 *
 * 现场（build\R3R_debug.log, 2026-10-28）：
 *   CPL-PATHFOUND veh=57 found=1
 *   CPL-BACK      pPrev=5,15 td=0 parent=15,15 ptd=2
 *   FSCP          tile=13,15 fail=notSeg best=54 ord=6 sf=1
 *   CPL-SAFE-FAIL veh=57 tile=5,15
 *   CPL-PF-FALLBACK veh=57 ret=0x0 dest=5,14 final=12,15
 * 挂接路径本身是对的（(15,15) 沿 y=15 股道直达车底），只是回溯经过的 (13,15) 上停着
 * 过路车 54。安全位判据把它当硬否决 ⇒ 整条路径作废 ⇒ train_cmd.cpp 降级普通寻路 ⇒
 * 目标 (12,15) 被车底自己占着永远到不了 ⇒ 只订到 (5,14)，而那是 y=14 的另一条股道
 * ⇒ 玩家看到的"走错股道"。
 *
 * 玩家口径（2026-10-28 原话）：「它自己的路径被挡住了那就等待啊，等到路径被放出来啊」。
 * 故此处只记录"本次 INVALID_TRACK 属于被别的车挡"，由 train_cmd.cpp 据此**不降级**、
 * 原地等待下一 tick 重算。found=0（真的没路）不置位，降级行为逐字不变。
 */
static bool _r3r_couple_path_blocked = false;

bool R3RCouplePathBlockedByThirdParty()
{
	return _r3r_couple_path_blocked;
}

/* R3R (第 569 轮, KI-786): 原第 525 轮的手写前向声明
 * `R3RReapOrphanReservationBits()` 已随"回收无主位"整体删除（见 ReserveSingleTrack()
 * 里的说明）。pbs.cpp 里的同名实现与观察表也一并移除。 */

/* R3R (第 572 轮续四, KI-795, 只读探针): YAPF 回滚清位的行写出端。
 * 与 pbs.cpp / train_cmd.cpp 同一约定：追加写工作目录下的 R3R_debug.log。 */
void R3RProbeYapfClear(const Train *v, TileIndex tile, Trackdir td, bool wrote)
{
	static FILE *r3r_probe_file = nullptr;
	static bool r3r_probe_tried = false;
	if (!r3r_probe_tried) {
		r3r_probe_tried = true;
		r3r_probe_file = fopen("R3R_debug.log", "a");
	}
	if (r3r_probe_file == nullptr) return;
	const bool was_reserved = HasReservedTracks(tile, TrackToTrackBits(TrackdirToTrack(td)));
	const Train *const owner = was_reserved && IsTileType(tile, TileType::Railway) && IsPlainRailTile(tile)
			? GetTrainForReservation(tile, TrackdirToTrack(td)) : nullptr;
	const std::string line = fmt::format(
			"R3RRESV-YAPF-CLEAR veh={} ord={} tile={},{} track={} wrote={} owner={} tick={}",
			(v != nullptr) ? (int)v->index.base() : -1,
			(v != nullptr) ? (int)v->current_order.GetType() : -1,
			(int)TileX(tile), (int)TileY(tile), (int)TrackdirToTrack(td),
			wrote ? 1 : 0,
			(owner != nullptr) ? (int)owner->index.base() : -1,
			(uint32_t)_tick_counter);
	fputs(line.c_str(), r3r_probe_file);
	fputc('\n', r3r_probe_file);
	fflush(r3r_probe_file);
}

/**
 * R3R (第 573 轮, KI-804): **普通寻路是否允许复用答案本缓存**（已获玩家授权）。
 *
 * 玩家 2026-12-09 原话：「普通寻路可以走答案本」。
 * ⇒ 授权成立，置 `true`。答案本只复用"上一次 A* 算出的同一目的地路径"，
 * 仍然逐格走 `ReserveSingleTrack()` 真订（订不上即作废回落 A*），
 * 因此不会让预留越过原生判据。
 *
 * 若要回到"完全不做缓存"，把它改成 `false` 即可（不需要动任何其它代码）。
 */
static constexpr bool R3R_ANSWER_BOOK_ENABLED = true;

/* R3R (第 572 轮, KI-790): 挂接寻路的订路开关，实现与说明在 pbs.cpp。
 * 手写前向声明，不改 .h（本树 ninja 不跟踪头文件依赖，改 .h 会触发全量重编）。 */
extern void R3RSetCouplePfReserving(bool on);

/* R3R (第 342 轮, 方案 ε-A): 把"自锁交叉"这个失败原因交回调用方。
 *
 * 背景（§37/§38 定案）：挂接寻路在某一格失败，可能是**自己的车节占住了交叉位**
 * （现场 15,14：veh=59 占 TRACK_X，57 想订 TRACK_LOWER）。这种路线物理上不可达——
 * 道岔位已锁在 X，计划里的 LOWER 永远等不到。而 ChooseTrainTrack 的
 * "cpl-partial-res" 出口会保留半截预留让车继续开，车于是沿被锁的 X 位直行，
 * 与计划方向矛盾（玩家实测的"走错岔道"）。
 *
 * yapf 对外只返回 PBSTileInfo，没有失败原因位，又不能为了一个标志去改 .h
 * （会触发全量重编），故沿用本文件既有的"手写前向声明"做法：这里定义，
 * src\train_cmd.cpp 侧手写 extern 声明并读取。语义是"最近一次预留尝试里，
 * 是否有格因自锁而订不上"，取走即清，且每次 TryReservePath 入口清零，
 * 不可能跨调用陈旧。 */
static TileIndex _r3r_selflock_tile = INVALID_TILE;
static uint32_t _r3r_selflock_veh = UINT32_MAX;

void R3RNoteSelfLock(TileIndex tile, VehicleID veh)
{
	_r3r_selflock_tile = tile;
	_r3r_selflock_veh = veh.base();
}

bool R3RTakeSelfLock(VehicleID veh, TileIndex *tile)
{
	if (_r3r_selflock_veh != veh.base()) return false;
	const TileIndex t = _r3r_selflock_tile;
	_r3r_selflock_veh = UINT32_MAX;
	_r3r_selflock_tile = INVALID_TILE;
	if (tile != nullptr) *tile = t;
	return true;
}

void R3RClearSelfLock()
{
	_r3r_selflock_veh = UINT32_MAX;
	_r3r_selflock_tile = INVALID_TILE;
}

/* R3R (答案本 / 2026-11-09): 上一次 A* 算出来的路径，下一次直接照抄铺预留。
 *
 * 为什么存这里而不存轨道位（见 R3R_perf_yapf_cache_plan_memo.md §17.1）：
 *   - 轨道位 `_m[t].m2` bit 8-11 上能存的只有"预留"= 排他占位，一旦写上就挡别人、
 *     随存档走、还必须由订它的车负责撤销（KI-203/345/346 全是撤销出事的伤疤）。
 *     答案若存那里，答案长度就等于预留长度，"答案长、预留短"直接失效。
 *   - 引擎侧存的是"记忆"：不占位、不挡人、失效就丢、零副作用。
 *
 * 为什么用文件内 static 表 + 非 static 接口（不碰 .h）：
 *   沿用本文件既有的跨文件通信做法（见 :59-71 R3RNoteSelfLock 那段注释）。
 *   数据本体 static，接口函数非 static，train_cmd.cpp 侧手写 extern 声明。
 *
 * 本表是纯运行时态：读档清空、卖车/解挂由 R3RAnswerDrop() 清。
 * 失效判据不外挂——抄答案时本来就要逐格 TryReserveRailTrack，订不上即失效。 */
struct R3RAnswerStep {
	TileIndex tile;
	Trackdir td;
};

static std::map<uint32_t, std::vector<R3RAnswerStep>> _r3r_answer_steps;
static std::map<uint32_t, PBSTileInfo> _r3r_answer_origin;
/* 记录该答案是为"哪个订单目的地"算的（v->dest_tile，订单目的地，不是 A* 的 res_dest_tile）。
 * 换单是唯一一个"车的物理状态一点没变、但答案指向完全错的地方"的失效场景：
 * origin 定位照样能命中（车确实还停在旧路径上），逐格预留也照样能订上
 * （轨道没变），于是会一路开到旧目的地。只有比对目的地才能抓到。 */
static std::map<uint32_t, TileIndex> _r3r_answer_dest;
static std::map<uint32_t, uint32_t> _r3r_answer_store_count;
static std::map<uint32_t, uint32_t> _r3r_answer_hit_count;

/* R3R (第 526 轮, KI-695): 联机时整本答案作废。
 *
 * 答案本把上一次 A* 的结果直接照抄来铺预留。单机里这是纯性能优化：命中与重新寻路
 * 得到的是"同一张地图上的同一条路"，偶尔抄到略不同的同代价解也无害，因为只有一台
 * 机器在跑。
 *
 * 联机不成立：服务端命中缓存铺出的预留，必须与中途加入的客户端重新 A* 铺出的预留
 * **逐格相同**，否则两端从那一 tick 起对地图的认知就分叉。同代价多解、
 * 以及缓存条目在 R3RAnswerDrop() 之外变陈旧，都会让这条等式不成立。
 *
 * 收口的办法是让联机两端**都不使用**答案本（而不是"只让客户端不用"）：
 * `_networking` 在服务端和客户端都为真，于是两端都走原生 A*，序列必然一致。
 * 代价是联机时失去这项优化（单机保留），这是正确性优先的取舍。
 * 与既有"开 desync/yapfdesync 调试时一律走原生寻路"同一处守卫。 */
extern bool _networking;

/** 丢弃某车的答案（卖车/解挂/掉头等链结构变化处显式调用；换单由回放里的目的地比对兜住）。reason 只用于探针。 */
void R3RAnswerDrop(VehicleID veh, const char *reason)
{
	const uint32_t key = veh.base();
	const bool had_answer = _r3r_answer_steps.erase(key) != 0;
	_r3r_answer_origin.erase(key);
	_r3r_answer_dest.erase(key);
	_r3r_answer_store_count.erase(key);
	_r3r_answer_hit_count.erase(key);
	if (!had_answer) return;
}

/** 本次 TryReservePath 逐格走过的 (tile, td)，成功后由 R3RAnswerCommit() 收进表。 */
static std::vector<R3RAnswerStep> _r3r_answer_build;

/* ---- R3R (第 560 轮, M6, D13): 既有答案本（L0）的存档端接口 ----
 *
 * D13 口径：既有答案本入档排在 L1 之后（L1 已在 M3 入档）。理由不变 —— 它是纯性能
 * 优化，丢了只损失一次 A*；而 L1 丢了移动闭塞状态机会错乱。
 *
 * **G-6 未验证就入档的风险要说清楚**：答案本的正确性建立在"A* 在同一地图上给出确定
 * 唯一解"之上。若存在同代价多解，那么"服务端抄缓存、客户端重算"本来就可能不一致
 * （这就是 KI-695 在联机下整体禁用它的原因）。入档让两端读**同一份**快照，只保证
 * "读档那一刻两端相同"，不保证"之后各自继续演进仍然相同"。所以本轮的入档是
 * **数据通路**，不解除 KI-695；两者的先后顺序仍是 D13 定的"先做 G-6 再解禁"。
 *
 * 失效语义保持不变：读档后第一次抄写若订不上，照旧 `R3RAnswerDrop()` 回落 A*。
 * 因此"读档瞬间地图已被别人改过"只会导致一次白存，不会导致错走。 */
size_t R3RAnswerCount()
{
	return _r3r_answer_steps.size();
}

bool R3RAnswerAt(size_t index, uint32_t *veh)
{
	if (index >= _r3r_answer_steps.size()) return false;
	auto it = _r3r_answer_steps.begin();
	std::advance(it, index);
	if (veh != nullptr) *veh = it->first;
	return true;
}

/**
 * 收集全部车号（升序），供 `R3RUpdateStateChecksum()` 每 tick 遍历。
 *
 * 不用 `R3RAnswerAt()` 循环：那个是 `std::advance`（O(n)），整体遍历就是 O(n²)。
 * 存档是低频事件、可以忍，但**校验和是每 tick 都跑的**，必须 O(n log n)。
 */
void R3RAnswerCollectKeys(std::vector<uint32_t> &out)
{
	out.clear();
	out.reserve(_r3r_answer_steps.size());
	for (const auto &kv : _r3r_answer_steps) out.push_back(kv.first);
}

bool R3RAnswerGetOrigin(uint32_t veh, uint32_t *tile, uint32_t *td)
{
	const auto it = _r3r_answer_origin.find(veh);
	if (it == _r3r_answer_origin.end()) return false;
	if (tile != nullptr) *tile = it->second.tile.base();
	if (td != nullptr) *td = (uint32_t)it->second.trackdir;
	return true;
}

bool R3RAnswerGetDest(uint32_t veh, uint32_t *dest)
{
	const auto it = _r3r_answer_dest.find(veh);
	if (it == _r3r_answer_dest.end()) return false;
	if (dest != nullptr) *dest = it->second.base();
	return true;
}

size_t R3RAnswerStepCount(uint32_t veh)
{
	const auto it = _r3r_answer_steps.find(veh);
	return (it == _r3r_answer_steps.end()) ? 0 : it->second.size();
}

bool R3RAnswerStepAt(uint32_t veh, size_t step, uint32_t *tile, uint32_t *td)
{
	const auto it = _r3r_answer_steps.find(veh);
	if (it == _r3r_answer_steps.end() || step >= it->second.size()) return false;
	if (tile != nullptr) *tile = it->second[step].tile.base();
	if (td != nullptr) *td = (uint32_t)it->second[step].td;
	return true;
}

/**
 * 清空整本答案（读档前调用，见 train_cmd.cpp 的 `R3RSessionStateReset()`）。
 *
 * 第 560 轮（M6, D13）之前这本表**没有**清空入口：它靠"抄的时候订不上就丢"自我纠错，
 * 所以同进程换档时残留行只会白抄一次。但一旦它随存档走（kind 19），残留就成了
 * "存档里没有、内存里却有"的行 —— 读档后第一次抄写可能抄到上一局的路径。
 * 因此必须在读档前显式清空。
 */
void R3RAnswerClear()
{
	_r3r_answer_steps.clear();
	_r3r_answer_origin.clear();
	_r3r_answer_dest.clear();
	_r3r_answer_store_count.clear();
	_r3r_answer_hit_count.clear();
	_r3r_answer_build.clear();
}

/** 读档：开始一辆车的答案（清空旧行，留下骨架）。步号跳号由 R3RAnswerLoadStep 判定。 */void R3RAnswerLoadBegin(uint32_t veh)
{
	_r3r_answer_steps[veh].clear();
}

void R3RAnswerLoadOrigin(uint32_t veh, uint32_t tile, uint32_t td)
{
	_r3r_answer_origin[veh] = PBSTileInfo(TileIndex(tile), (Trackdir)td, true);
}

void R3RAnswerLoadDest(uint32_t veh, uint32_t dest)
{
	_r3r_answer_dest[veh] = TileIndex(dest);
}

void R3RAnswerLoadStep(uint32_t veh, uint32_t step, uint32_t tile, uint32_t td)
{
	const auto oit = _r3r_answer_origin.find(veh);
	if (oit == _r3r_answer_origin.end()) return; // 头行缺失：整条丢弃
	std::vector<R3RAnswerStep> &steps = _r3r_answer_steps[veh];
	/* 行缺失（步号跳号）= "半截答案" ⇒ 整条丢弃回落 A*。宁可不抄，不可抄半截。 */
	if (step != steps.size()) {
		R3RAnswerDrop(VehicleID((uint16_t)veh), "load-gap");
		return;
	}
	steps.push_back(R3RAnswerStep{TileIndex(tile), (Trackdir)td});
}

/** 读档收尾：丢掉不足两步的答案（无法回答"下一步"）。 */
void R3RAnswerLoadFinalise()
{
	for (auto it = _r3r_answer_steps.begin(); it != _r3r_answer_steps.end(); ) {
		if (it->second.size() < 2) {
			_r3r_answer_origin.erase(it->first);
			_r3r_answer_dest.erase(it->first);
			it = _r3r_answer_steps.erase(it);
		} else {
			++it;
		}
	}
}

/* R3R (第 557 轮, M3): **L1 轨迹层（"虚预留"）**。
 *
 * 玩家口径（D1~D14 定案，第 553 轮 §1.3）：把"路径规划"与"预留声明"拆成两层。
 * 这里的 L1 只回答"下一步该走哪根轨"，**不声明任何独占**；L2（地图上的预留位）
 * 仍然只由 TryReserveRailTrackdir() 写。
 *
 * 与答案本（下称 L0）的三点本质区别，决定它必须是独立的一张表：
 *
 *  1. **"订不上"的含义相反**。L0 逐格 ReserveSingleTrack()，订不上就认定"答案已失效"
 *     并整条丢弃；而在移动闭塞里"订不上"是**正常状态**（前车就压在那里）。同一个
 *     布尔返回值承担两种相反语义，混在一张表里会让固定闭塞替移动闭塞背风险。
 *  2. **岔路不再收手**。L0 抄到岔路格就 break（"岔路之后走向是决策，不作数"）；
 *     D4 明确允许区间内走岔道，走向必须由本层固定，不能落到 FindFirstTrackdir()。
 *  3. **联机下必须与 L0 同样禁用**（第 565 轮 KI-783 订正）。
 *     M3 当初写的是"L1 只是查询，真订位仍由两端都跑的 TryReserveRailTrackdir() 决定，
 *     因此不需要那道闸"。**这条理由在 M4 就不再成立了**：M4 的 D4 让区间内遇岔道时用
 *     `R3RRoutePlanNext()` 决定走哪根轨，于是 L1 从"纯查询"变成了**决策输入**。
 *     而 L1 的内容来自各端自己那次 A\* 的逐格序列 ⇒ 只要 A\* 有任何非确定性（G-6），
 *     就会经由"L1 → 岔道选择 → 铺不同的预留 → 走不同的道"直接传导成联机失步。
 *     修法：与 L0 完全同构 —— 写入端（`R3RRoutePlanCommit`）与消费端
 *     （`R3RRoutePlanNext`）都加 `_networking` 闸，**两端都拦**。
 *     代价：联机下区间内遇岔道退回 A\*（`okay=false`，与"该功能不存在"逐字一致）；
 *     移动闭塞的核心（按制动距离铺预留、跟车间隔、棘轮加速）不依赖 L1，全部保留。
 *
 * 生命周期：与 L0 同源（主寻路成功后提交），但**不因订不上而失效**；离开移动闭塞
 * 状态、换单、链结构变化时由调用方 drop（D11）。 */
static std::map<uint32_t, TileIndex> _r3r_route_dest;
static std::map<uint32_t, std::vector<R3RAnswerStep>> _r3r_route_steps;
/* 排序后的车号缓存，供存档端按序号遍历（std::map 本身有序，但存档端要按下标取）。 */
static std::vector<uint32_t> _r3r_route_index;
static bool _r3r_route_index_dirty = true;

static void R3RRoutePlanTouchIndex()
{
	_r3r_route_index_dirty = true;
}

/** 丢弃某车的 L1 轨迹（卖车/解挂/掉头/离开区间）。 */
void R3RRoutePlanDrop(VehicleID veh, const char *reason)
{
	const uint32_t key = veh.base();
	if (_r3r_route_steps.erase(key) == 0 && _r3r_route_dest.erase(key) == 0) return;
	_r3r_route_dest.erase(key);
	R3RRoutePlanTouchIndex();
}

/** 会话态清空（读档前 / Load_R3DS 开头）。 */
void R3RRoutePlanClear()
{
	_r3r_route_steps.clear();
	_r3r_route_dest.clear();
	R3RRoutePlanTouchIndex();
}

/** 把本次刚铺过的路径**复制**一份进 L1（L0 的 R3RAnswerCommit 会 swap 走原向量）。 */
void R3RRoutePlanCommit(VehicleID veh, TileIndex order_dest)
{
	/* R3R (第 565 轮, KI-783): 联机下**不写入**，与 L0 完全同构（见上方 P-4 第③条）。
	 *
	 * 为什么必须拦在写入端：L1 的每一行都来自**本端自己那次 A\*** 的逐格序列。
	 * 若两端 A\* 在"同代价多解"时给出不同路径（G-6 尚未验证），L1 就会不同；
	 * 而 L1 现在是岔道决策的输入（M4/D4）⇒ 直接失步。
	 * 只拦消费端不够：L1 进存档也进校验和（kind 18），两端内容不同会报出
	 * **假失步**（模拟其实一致）。所以写入端也要拦，让两端都是空表。 */
	if (_networking) {
		R3RRoutePlanDrop(veh, "networking");
		return;
	}
	const uint32_t key = veh.base();
	if (_r3r_answer_build.size() < 2) {
		R3RRoutePlanDrop(veh, "empty");
		return;
	}
	_r3r_route_steps[key] = _r3r_answer_build;
	_r3r_route_dest[key] = order_dest;
	R3RRoutePlanTouchIndex();
}

/**
 * 查询：车停在 (origin_tile, origin_td) 时，L1 说下一步走哪根轨。
 *
 * 这是 M4 让移动闭塞"沿答案本延伸"的唯一入口，也是它替代
 * `FindFirstTrackdir(ft.new_td_bits)`（train_cmd.cpp 的 walk 主循环）的地方。
 * 今天还没有调用者。
 *
 * @return false 表示本车没有轨迹 / origin 不在这条轨迹上（调用方回落到原生做法）。
 */
bool R3RRoutePlanNext(const Train *v, TileIndex origin_tile, Trackdir origin_td, Trackdir *next_td)
{
	/* R3R (第 565 轮, KI-783): 联机下**不消费**，与 L0 的 `R3RAnswerReplay()` 同构。
	 *
	 * 双保险：即使本端 L1 里还有行（例如读了单机存档带进来的 kind 18，
	 * 那种情况下两端内容相同、本可安全使用），也一律不用。
	 * 理由是"决策输入必须只来自同步量"这条不变量要比"能不能少跑一次 A\*"重要得多 ——
	 * 一次失步的代价远大于联机下多跑几次 A\*。 */
	if (_networking) return false;
	if (v == nullptr) return false;
	const uint32_t key = v->index.base();
	auto it = _r3r_route_steps.find(key);
	if (it == _r3r_route_steps.end()) return false;
	/* 换单：物理状态没变、轨迹却指向别处。与 L0 用同一个判据（`_r3r_answer_dest`）。 */
	const auto dit = _r3r_route_dest.find(key);
	if (dit == _r3r_route_dest.end() || dit->second != v->dest_tile) return false;

	const std::vector<R3RAnswerStep> &steps = it->second;
	for (size_t i = 0; i + 1 < steps.size(); i++) {
		if (steps[i].tile == origin_tile && steps[i].td == origin_td) {
			if (next_td != nullptr) *next_td = steps[i + 1].td;
			return true;
		}
	}
	return false;
}

/* ---- 存档端接口（写侧在 train_cmd.cpp 的 Save_R3DS） ---- */

size_t R3RRoutePlanCount()
{
	if (_r3r_route_index_dirty) {
		_r3r_route_index.clear();
		_r3r_route_index.reserve(_r3r_route_steps.size());
		for (const auto &kv : _r3r_route_steps) _r3r_route_index.push_back(kv.first);
		_r3r_route_index_dirty = false;
	}
	return _r3r_route_index.size();
}

bool R3RRoutePlanAt(size_t index, uint32_t *veh)
{
	if (index >= R3RRoutePlanCount()) return false;
	if (veh != nullptr) *veh = _r3r_route_index[index];
	return true;
}

bool R3RRoutePlanGetDest(uint32_t veh, uint32_t *dest)
{
	const auto it = _r3r_route_dest.find(veh);
	if (it == _r3r_route_dest.end()) return false;
	if (dest != nullptr) *dest = it->second.base();
	return true;
}

size_t R3RRoutePlanStepCount(uint32_t veh)
{
	const auto it = _r3r_route_steps.find(veh);
	return (it == _r3r_route_steps.end()) ? 0 : it->second.size();
}

bool R3RRoutePlanStepAt(uint32_t veh, size_t step, uint32_t *tile, uint32_t *td)
{
	const auto it = _r3r_route_steps.find(veh);
	if (it == _r3r_route_steps.end() || step >= it->second.size()) return false;
	if (tile != nullptr) *tile = it->second[step].tile.base();
	if (td != nullptr) *td = (uint32_t)it->second[step].td;
	return true;
}

/* ---- 读档端接口（读侧在 train_cmd.cpp 的 Load_R3DS） ---- */

void R3RRoutePlanLoadDest(uint32_t veh, uint32_t dest)
{
	_r3r_route_dest[veh] = TileIndex(dest);
	_r3r_route_steps[veh].clear();
	R3RRoutePlanTouchIndex();
}

void R3RRoutePlanLoadStep(uint32_t veh, uint32_t step, uint32_t tile, uint32_t td)
{
	const auto dit = _r3r_route_dest.find(veh);
	if (dit == _r3r_route_dest.end()) return; // 该车已被判为残破，丢弃后续行
	std::vector<R3RAnswerStep> &steps = _r3r_route_steps[veh];
	/* 行缺失（步号跳号）= "半截答案"，整条丢弃回落 A*。宁可重算，不可抄半截。 */
	if (step != steps.size()) {
		_r3r_route_dest.erase(veh);
		_r3r_route_steps.erase(veh);
		R3RRoutePlanTouchIndex();
		return;
	}
	steps.push_back(R3RAnswerStep{TileIndex(tile), (Trackdir)td});
	R3RRoutePlanTouchIndex();
}

/** 读档收尾：丢掉不足两步的车（无法回答"下一步"）。 */
void R3RRoutePlanFinalise()
{
	for (auto it = _r3r_route_steps.begin(); it != _r3r_route_steps.end(); ) {
		if (it->second.size() < 2) {
			_r3r_route_dest.erase(it->first);
			it = _r3r_route_steps.erase(it);
		} else {
			++it;
		}
	}
	R3RRoutePlanTouchIndex();
}

/** 把本次刚铺过的路径收进答案本。只在主寻路（非 unstafe_pos）路径上调用。 */
static void R3RAnswerCommit(VehicleID veh, TileIndex order_dest)
{
	/* R3R (第 526 轮, KI-695): 联机时不写入（见上方 _networking 那段说明）。 */
	if (_networking) {
		_r3r_answer_build.clear();
		return;
	}
	const uint32_t key = veh.base();
	if (_r3r_answer_build.size() < 2) {
		_r3r_answer_build.clear();
		return;
	}
	std::vector<R3RAnswerStep> &dst = _r3r_answer_steps[key];
	dst.swap(_r3r_answer_build);
	_r3r_answer_origin[key] = PBSTileInfo(dst.front().tile, dst.front().td, true);
	_r3r_answer_dest[key] = order_dest;
	++_r3r_answer_store_count[key];
}

template <typename Tpf> void DumpState(Tpf &pf1, Tpf &pf2)
{
	DumpTarget dmp1, dmp2;
	pf1.DumpBase(dmp1);
	pf2.DumpBase(dmp2);

#if defined(UNIX) && defined(__GLIBC__)
	static unsigned int num = 0;
	int pid = getpid();
	std::string fn1;
	std::string fn2;
	std::optional<FileHandle> f1;
	std::optional<FileHandle> f2;
	for(;;) {
		fn1 = fmt::format("yapf-{}-{}-1.txt", pid, num);
		f1 = FileHandle::Open(fn1, "wx");
		if (!f1.has_value() && errno == EEXIST) {
			num++;
			continue;
		}
		fn2 = fmt::format("yapf-{}-{}-2.txt", pid, num);
		f2 = FileHandle::Open(fn2, "w");
		num++;
		break;
	}
	Debug(desync, 0, "Dumping YAPF state to {} and {}", fn1, fn2);
#else
	auto f1 = FileHandle::Open("yapf1.txt", "wt");
	auto f2 = FileHandle::Open("yapf2.txt", "wt");
#endif
	assert(f1.has_value());
	assert(f2.has_value());
	fwrite(dmp1.output_buffer.data(), 1, dmp1.output_buffer.size(), *f1);
	fwrite(dmp2.output_buffer.data(), 1, dmp2.output_buffer.size(), *f2);
}

template <class Node>
struct CYapfReserveTrackSafePositionNodes {
	static inline std::vector<Node *> safe_position_nodes;
};

template <class Types>
class CYapfReserveTrack {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

private:
	TileIndex res_dest_tile;   ///< The reservation target tile
	Trackdir res_dest_td;      ///< The reservation target trackdir
	Node *res_dest_node;       ///< The reservation target node
	TileIndex res_fail_tile;   ///< The tile where the reservation failed
	Trackdir res_fail_td;      ///< The trackdir where the reservation failed
	TileIndex origin_tile;     ///< Tile our reservation will originate from

	bool FindSafePositionProc(TileIndex tile, Trackdir td)
	{
		if (IsSafeWaitingPosition(Yapf().GetVehicle(), tile, td, true, !TrackFollower::Allow90degTurns())) {
			this->res_dest_tile = tile;
			this->res_dest_td = td;
			return false;   // Stop iterating segment
		}
		return true;
	}


	/* R3R（第 528 轮, M1, 玩家 2026-11-29 拍板）：FindSafeCouplePositionProc() 整块删除
	 * （约 180 行）。
	 *
	 * 它做的是"回溯时逐格预判这一格能不能过"：沿站台双向扫链头、比 TrackdirToTrack、
	 * 数链头数、对别人预留位 `TryReserveRailTrack()` 试订一次再撤销、识别"占位者是自己"
	 * 并豁免。这些判断把原生成本模型里的**软成本**（yapf_costrail.hpp 的
	 * ReservationCost：站台预留 = rail_pbs_station_penalty、交叉预留 =
	 * rail_pbs_cross_penalty，都是"这条路贵一点"）硬化成**硬否决**（"这条路不存在"）。
	 *
	 * 结果是同一问题两个答案：A* 说可走，回溯说不存在。现场族：
	 *   KI-510 / KI-358（自己挡自己 ⇒ 回溯硬失败 ⇒ 挂接寻路永远出不来）
	 *   KI-516（一格被挡 ⇒ 整条路作废 ⇒ 原地不动）
	 *   KI-690 / KI-691（为它打的"截断/收在安全位"两块补丁，已随它一并删除）
	 *   KI-562（多链头格"判不了就不放行"的口径，本质是这块预判的副产物）
	 *
	 * 判定职责本就分散在正确的位置：可达性归 follower（follow_track.hpp 的
	 * CanEnterNewTile 完全不查预留），能不能订归 TryReserveRailTrack。回溯只需回答
	 * "路径的起点节点是哪个"，与普通寻路一致。
	 *
	 * 附：FindSafePositionProc() 保留不动 —— 那是原生"安全位"判据，普通寻路在用。 */

	/**
	 * R3R (第 571 轮, KI-787): 本次订路里**没有真正写地图**的格。
	 *
	 * `TryReserveRailTrack()` 的 pair/self air 豁免（pbs.cpp:459-474 等）对
	 * "已被本链或配对伙伴订着"的位返回 true 却**不写地图**。这个 true 只表示
	 * "可以继续往前走"，不表示"这一位归我"。第 570 轮日志（build\R3R_debug.log）
	 * 证实：挂接机车的 `TryReservePath()` 连续 8 格把伙伴**整段站台**当 air 通过，
	 * 随后失败回滚，`UnreserveSingleTrack()` 把这些没写过的格逐个释放 ——
	 * 站台格一支就是 `SetRailStationReservation(false)`，整段平台位归零。
	 *
	 * 记录判据是"订之前这一格就已经被订着"（TryReserveTrack() 对已订位返回 false），
	 * 精确且不依赖任何归属推断。`UnreserveSingleTrack()` 遇到它们直接跳过。
	 */
	std::vector<std::pair<TileIndex, Trackdir>> r3r_air_path;
	/* R3R (第 572 轮续四, KI-795, **只读**): 本次订路真正写进地图的位。
	 * 只为回答"回滚清掉的那一位，是本次写的还是别人的"，不参与任何判定。 */
	std::vector<std::pair<TileIndex, Trackdir>> r3r_written_path;

	/** R3R (第 572 轮续四, KI-795): 这一格是不是本次真正写进地图的。 */
	bool R3RIsWrittenTile(TileIndex tile, Trackdir td) const
	{
		for (const auto &wb : this->r3r_written_path) {
			if (wb.first == tile && wb.second == td) return true;
		}
		return false;
	}

	/** R3R (第 571 轮, KI-787): 这一格是不是只 air 通过、没被本次订路过。 */
	bool R3RIsAirTile(TileIndex tile, Trackdir td) const
	{
		for (const auto &ab : this->r3r_air_path) {
			if (ab.first == tile && ab.second == td) return true;
		}
		return false;
	}

	/** R3R (第 571 轮, KI-787): 站台格按格号判（整格位与轨向无关）。 */
	bool R3RIsAirStationTile(TileIndex tile) const
	{
		for (const auto &ab : this->r3r_air_path) {
			if (ab.first == tile) return true;
		}
		return false;
	}

	/**
	 * Reserve a railway platform. Tile contains the failed tile on abort.
	 * @param tile The start tile.
	 * @param dir The direction to reserve further tiles in.
	 * @return \c true iff reservation succeeded.
	 */
	bool ReserveRailStationPlatform(TileIndex &tile, DiagDirection dir, Trackdir td)
	{
		TileIndex     start = tile;
		TileIndexDiff diff = TileOffsByDiagDir(dir);

		do {
			/* R3R (第 402 轮, KI-571): 原来这里是硬判 `HasStationReservation(tile)`
			 * ⇒ 只要整格位被任何人占着就整段失败。而 `TryReserveRailTrack()` 的
			 * Station 分支早已有 RESV-PAIR-AIR / RESV-SELF-AIR 语义（第 345/368 轮）：
			 * 归**配对伙伴**或**自己**的整格位是"空气"——不写、不失败。
			 *
			 * 站台段正是挂接的终点段，目标车底自己占着平台末端完全正常（物理事实）：
			 * 现场 booked=2/3、`tile=248,133 owner=5 selfheld=0`，而 veh=5 就是配对
			 * 目标链的一员 —— 硬判让整段平台一格都订不上，机车再也进不了站台。
			 * 改走同一个入口后：空格照旧订上；伙伴/自己的位当空气继续推进
			 * （于是 130/131/132 这些**没被车底压住**的格能被订到，机车才能开进去
			 * 贴住车底）；别人的位仍然失败，不越权。
			 * trigger_stations=false：随机化仍在末尾统一触发一次，与改动前一致。 */
			/* R3R (第 432 轮, KI-626): 上面那笔改动把"整格位预留"换成了逐格
			 * TryReserveRailTrack()，于是这个循环**第一次真的逐格检查"这格有没有
			 * 这条轨"**——而 `td` 只是**进入站台那一格**的 trackdir，整段平台每格
			 * 都在复用它。IsCompatibleTrainStationTile() 只保证同站/同轴/轨型兼容，
			 * 并不保证每格都真有入口那条轨（站台两端接不同 track 的弯道时就会不同），
			 * 走到那种格必然触发 pbs.cpp:545 的断言（现场 tile 107,127）。
			 *
			 * 关键：TryReserveRailTrack() 的 Station 分支写的是**整格位**
			 * (SetRailStationReservation)，`track` 参数在那一支一次都没被读——
			 * 只被 545 行的断言检查。所以这里改用**该格真实存在的轨道**喂进去，
			 * 对预留语义零影响，只是让断言拿到一个必然成立的值。 */
			const TrackBits plat_tracks = TrackdirBitsToTrackBits(GetTileTrackdirBits(tile, ::TransportType::Rail, 0));
			if (plat_tracks == TRACK_BIT_NONE) return false;
			const Track plat_track = FindFirstTrack(plat_tracks);
			/* R3R (第 571 轮, KI-787): 订之前整格位就已订着 ⇒ 本次只 air 通过，不写地图。 */
			const bool r3r_plat_was_booked = HasStationReservation(tile);
			if (!TryReserveRailTrack(tile, plat_track, false)) return false;
			if (r3r_plat_was_booked) this->r3r_air_path.emplace_back(tile, td);
			else this->r3r_written_path.emplace_back(tile, td);
			MarkTileDirtyByTile(tile, VMDF_NOT_MAP_MODE);
			tile = TileAdd(tile, diff);
		} while (IsCompatibleTrainStationTile(tile, start) && tile != this->origin_tile);

		auto *st = Station::GetByTile(start);
		TriggerStationRandomisation(st, start, StationRandomTrigger::PathReservation);
		TriggerStationAnimation(st, start, StationAnimationTrigger::PathReservation);

		return true;
	}

	/**
	 * Reserve a single track/platform.
	 * @param tile The start tile.
	 * @param td The track direction that is to be reserved.
	 * @return \c true iff reservation succeeded.
	 * @param reserver Explicit vehicle to reserve for. Passed only by the answer-book
	 *                 replay, which runs *before* FindPath(); at that point
	 *                 Yapf().GetVehicle() is still nullptr (yapf_base.hpp only assigns
	 *                 `vehicle` inside FindPath()), so it must never be used there.
	 */
	bool ReserveSingleTrack(TileIndex tile, Trackdir td, const Train *reserver = nullptr)
	{
		const Train *const veh = (reserver != nullptr) ? reserver : Yapf().GetVehicle();
		if (IsRailStationTile(tile)) {
			if (!ReserveRailStationPlatform(tile, TrackdirToExitdir(ReverseTrackdir(td)), td)) {
				/* Platform could not be reserved, undo. */
				this->res_fail_tile = tile;
				this->res_fail_td = td;
			}
		} else {
			/* R3R (第 569 轮, KI-786): **不再回收"无主位"**。
			 *
			 * 第 525 轮 (KI-690) 曾在这里插入"订不上就先把无主位清掉再重试一次"
			 * （`R3RReapOrphanReservationBits()`）。那个动作的判据是**推断**出来的
			 * 归属（沿预留走到尽头看有没有车 + 所有链头的可达范围），而这条函数是
			 * 主寻路与挂接寻路**共用**的订路入口，没有订单闸门。
			 *
			 * 玩家 2026-12-09 现场（v1.1.0 发行版、真实制动、无移动闭塞、两例都是
			 * 普通寻路）：「一列车的预留尝试铺设进入已经被预留独占的路径…自己跟别人的
			 * 预留都紊乱了」。真实制动下预留长达几十格、终点是列车前方还没车停的未来
			 * 安全位，正是"走到尽头没有车"最容易成立的情形 ⇒ 判据把**活车的长预留**
			 * 判成无主 ⇒ 清掉别人正在用的位 ⇒ 同一 tick 在这里重订成功。
			 *
			 * 原生没有"孤儿位"这个概念：`TryReserveTrack()` 对已订/交叉的位一律返回
			 * false，订不上就退回、绝不改地图；残留的无主位由玩家手动拆轨重建清除
			 * （玩家 2026-12-09 拍板："我们把'回收无主位'整体删除"，口径同原生）。
			 *
			 * 因此恢复原生语义：订不上 = 失败，已订部分由上层 `TryReservePath()` /
			 * `ReserveSingleTrack()` 的回滚逻辑处理。手工清理仍可用控制台命令
			 * `r3r_resv_purge`（第 238 轮），它只清"确实没有车站在尽头"的位，且由玩家
			 * 显式触发，不会在每 tick 的寻路里静默改地图。 */
			const bool r3r_was_booked = HasReservedTracks(tile, TrackToTrackBits(TrackdirToTrack(td)));
			if (!TryReserveRailTrackdir(veh, tile, td)) {
				/* Tile couldn't be reserved, undo. */
				this->res_fail_tile = tile;
				this->res_fail_td = td;
				return false;
			}
			if (r3r_was_booked) this->r3r_air_path.emplace_back(tile, td);
			else this->r3r_written_path.emplace_back(tile, td);

			if (IsRailWaypointTile(tile)) {
				auto *st = BaseStation::GetByTile(tile);
				TriggerStationRandomisation(st, tile, StationRandomTrigger::PathReservation);
				TriggerStationAnimation(st, tile, StationAnimationTrigger::PathReservation);
			}
		}

		return tile != this->res_dest_tile || td != this->res_dest_td;
	}

	/**
	 * Unreserve a single track/platform. Stops when the previous failure is reached.
	 * @param tile The start tile.
	 * @param td The track direction that is to be unreserved.
	 * @return \c true iff the unreservation succeeded.
	 */
	bool UnreserveSingleTrack(TileIndex tile, Trackdir td)
	{
		/* R3R (第 571 轮, KI-787): **只释放本次调用真正写下的位**。
		 *
		 * air 通过的格（伙伴/本链原有的预留）不属于本次调用：上游在这里无害，
		 * 因为上游订到第一个被占的格就失败、回滚到它就停，永远不会越过别人的站台；
		 * R3R 的 air 豁免让路径继续往里走，回滚于是开始清别人的活位 ——
		 * 站台格一支就是整段平台清空（第 570 轮现场 20 tick 一轮）。 */
		if (IsRailStationTile(tile)) {
			TileIndex     start = tile;
			TileIndexDiff diff = TileOffsByDiagDir(TrackdirToExitdir(ReverseTrackdir(td)));
			while ((tile != this->res_fail_tile || td != this->res_fail_td) && IsCompatibleTrainStationTile(tile, start)) {
				if (!this->R3RIsAirStationTile(tile)) SetRailStationReservation(tile, false);
				tile = TileAdd(tile, diff);
			}
		} else if ((tile != this->res_fail_tile || td != this->res_fail_td) && !this->R3RIsAirTile(tile, td)) {
			/* R3R (第 572 轮续四, KI-795, 只读): wrote=0 表示**回滚在清自己没写过的位**
			 * （现象 2 的确证）。这是唯一绕开"沿链推断归属"的判据。 */
			extern void R3RProbeYapfClear(const Train *v, TileIndex tile, Trackdir td, bool wrote);
			R3RProbeYapfClear(this->Yapf().GetVehicle(), tile, td, this->R3RIsWrittenTile(tile, td));
			UnreserveRailTrackdir(tile, td);
		}
		return (tile != this->res_dest_tile || td != this->res_dest_td) && (tile != this->res_fail_tile || td != this->res_fail_td);
	}

public:
	/**
	 * Set the target to where the reservation should be extended.
	 * @param node The destination node.
	 * @param tile The destination tile.
	 * @param td The destination track direction.
	 */
	/**
	 * R3R (修法第三档 S2): 按"物理格序"逐格预订 —— 两遍法的第二遍。
	 *
	 * 与 TryReservePath 的区别：后者按 YAPF 节点链订，而节点 segment 是跨站台
	 * 合并的，按它订会把车底整段一起订进去；本函数只订摸路(rp)实际走过的那几格，
	 * 止于会合点。
	 *
	 * KI-563（2026-11-06）：预留粒度按原生 PBS —— 遇到第一个订不上的格（信号 /
	 * 他人预留）就停，已订上的格**保留**，下一个 tick 由 TryReservePath 重新摸路
	 * 续订。只有一格都订不上才返回失败。
	 *
	 * KI-563 修法 D（2026-11-07，第 395 轮）：截断判据由「第一个信号格」改为
	 * 「第一个安全停车位」（IsSafeWaitingPosition），与原生 PBS / 驾驶预留
	 * （ExtendTrainReservation）用同一把尺子。
	 *
	 * @param steps 摸路产出的 (格, 轨) 序列。
	 * @param booked 出参：已成功预订的格数。
	 * @return booked > 0 为 true（可能是部分预留）。
	 */
	bool R3RReservePathSequence(const std::vector<std::pair<TileIndex, Trackdir>> &steps, size_t &booked)
	{
		booked = 0;
		this->r3r_air_path.clear();
		this->r3r_written_path.clear();
		this->r3r_written_path.clear();
		this->res_fail_tile = INVALID_TILE;
		/* R3R (REG-359-L 探针, 只读): 以前失败只把格写进 res_fail_tile，不打日志，
		 * 于是 CPL-RESERVE 只报 booked=0，"哪一格 / 第几个 / 被谁挡"全靠猜。
		 * 判读:
		 *   nth/total      —— 第几格失败(0 基) / 共几格待订(等于 path)
		 *   booked-before  —— 失败前已订上的格数；整批回滚后 CPL-RESERVE 必报 booked=0
		 *   owner/otile/ospd/ord —— 该格现有预留的归属者(Arbitrated 版，KI-350 口径)
		 *   selfheld       —— 归属者与询路车同链(自锁)；0 表示第三方
		 *   type/plain/st/depot —— 格型，区分"站台整格位冲突"与"普通轨位冲突"
		 * 本探针不改控制流: 失败仍然整批回滚。 */
		bool stopped_at_goal = false;
		Train *const r3r_coupler = const_cast<Train *>(Train::From(Yapf().GetVehicle()));
		/* R3R (第 511 轮, KI-684 A 方案): 挂接预留的**站台硬边界**。
		 *
		 * 玩家口径（2026-11-26 原话）：「KI684 的核心是 veh15 的挂接寻路预留超出
		 * 站台，也就是说，预留从站台一边进入，又从另一边出来，但 veh15 的命令是
		 * 去那个站台挂接。」⇒ 缺陷维度是**范围**（预留终止边界缺失），不是槽位、
		 * 不是双写、不是撞车。
		 *
		 * 判据只有一条：**配对伙伴所在的那一段站台（连续同站、同轴、同轨，直到
		 * 遇到不可兼容格为止）就是预留范围的右界**。摸路一旦踩进这段站台，之后
		 * 就不再往站台外铺；站台被 TrackFollower 整段跳格（tiles_skipped 让
		 * r3r_resv_path 里根本没有站台格）时，用同排坐标的"整段跨过"判据兜住。
		 *
		 * 停止优先于延伸：最坏结果是少订一格（机车多等一 tick 重算再续订），绝不
		 * 多订到站台外 —— 后者正是玩家看到的"预留从站台一边穿到另一边"。
		 *
		 * 作用域刻意收窄：只对"配对伙伴停在站台上"的挂接生效。伙伴在库里/野地/
		 * 路点上时 r3r_plat_ref 保持 INVALID_TILE，本段逻辑整块不参与，行为逐字
		 * 不变（普通行驶列车根本不进这个函数）。 */
		TileIndex r3r_plat_ref = INVALID_TILE;
		int r3r_pair_idx = -1;
		{
			const Train *r3r_partner = R3RGetCouplePairPartner(r3r_coupler);
			if (r3r_partner != nullptr) r3r_pair_idx = (int)r3r_partner->index.base();
			for (const Train *t = r3r_partner; t != nullptr; t = t->Next()) {
				if (IsRailStationTile(t->tile) && !IsRailWaypointTile(t->tile)) {
					r3r_plat_ref = t->tile;
					break;
				}
			}
			/* R3R (第 515 轮, KI-684): 配对锁不是可靠锚点。
			 * 现场读数 `CPL-PAIRSCAN tick=41925 act=15 ... best=118 bestDist=23
			 * paired=-1` —— 寻路那一刻 veh=15 的锁还没建立（锁是 CPL-PAIRLOCK 在
			 * 别的 tick 扫出来的，且属于 75/18 那一对），于是
			 * R3RGetCouplePairPartner() 返回 nullptr、整块站台判据被静默跳过，
			 * 第 514 轮才会"EXT-STOP 一次都不出现"。
			 *
			 * 补两个不依赖锁的锚点（顺序即优先级）：
			 *   ① 摸路终点 steps.back()：它是 SetReservationTarget() 收到的会合点，
			 *      必然紧邻配对车底；
			 *   ② 会合点同排 ±8 格内第一个真站台格（排除路点）。
			 * 都找不到才放弃 —— 此时行为退回第 511 轮之前，逐字不变。 */
			if (r3r_plat_ref == INVALID_TILE && !steps.empty()) {
				const TileIndex r3r_goal = steps.back().first;
				if (IsRailStationTile(r3r_goal) && !IsRailWaypointTile(r3r_goal)) {
					r3r_plat_ref = r3r_goal;
				} else {
					for (int d = 1; d <= 8 && r3r_plat_ref == INVALID_TILE; d++) {
						const int dx4[4] = { d, -d, 0, 0 };
						const int dy4[4] = { 0, 0, d, -d };
						for (int k = 0; k < 4; k++) {
							const TileIndex nt = TileAddWrap(r3r_goal, dx4[k], dy4[k]);
							if (nt == INVALID_TILE) continue;
							if (IsRailStationTile(nt) && !IsRailWaypointTile(nt)) {
								r3r_plat_ref = nt;
								break;
							}
						}
					}
				}
			}
			/* 判据完全没有锚点时也必须留痕：否则"日志里没有"无法与"没走到这里"
			 * 区分（第 514 轮就栽在这上面）。按车号节流，每车只报一次。 */
			if (r3r_plat_ref == INVALID_TILE) {
				static uint32_t r3r_noref_seen[64] = { 0 };
				const uint32_t r3r_vk = (uint32_t)r3r_coupler->index.base() + 1;
				bool r3r_seen = false;
				for (int k = 0; k < 64; k++) {
					if (r3r_noref_seen[k] == r3r_vk) { r3r_seen = true; break; }
				}
				if (!r3r_seen) {
					for (int k = 0; k < 63; k++) r3r_noref_seen[k] = r3r_noref_seen[k + 1];
					r3r_noref_seen[63] = r3r_vk;
				}
			}
		}
		int r3r_plat_lo = 0;      ///< 站台沿轴向的低端坐标（含）
		int r3r_plat_hi = 0;      ///< 站台沿轴向的高端坐标（含）
		int r3r_plat_perp = 0;    ///< 站台所在那一排的垂直坐标（Axis::X ⇒ TileY）
		bool r3r_plat_row_x = true; ///< 站台轴向是 X（沿 x 延伸）还是 Y
		if (r3r_plat_ref != INVALID_TILE) {
			r3r_plat_row_x = (GetRailStationAxis(r3r_plat_ref) == Axis::X);
			r3r_plat_perp = r3r_plat_row_x ? (int)TileY(r3r_plat_ref) : (int)TileX(r3r_plat_ref);
			const int r3r_plat_dx = r3r_plat_row_x ? 1 : 0;
			const int r3r_plat_dy = r3r_plat_row_x ? 0 : 1;
			TileIndex r3r_plat_end = r3r_plat_ref;
			for (int k = 0; k < 64; k++) {
				const TileIndex nt = TileAddWrap(r3r_plat_end, r3r_plat_dx, r3r_plat_dy);
				if (nt == INVALID_TILE || !IsCompatibleTrainStationTile(nt, r3r_plat_ref)) break;
				r3r_plat_end = nt;
			}
			r3r_plat_hi = r3r_plat_row_x ? (int)TileX(r3r_plat_end) : (int)TileY(r3r_plat_end);
			r3r_plat_end = r3r_plat_ref;
			for (int k = 0; k < 64; k++) {
				const TileIndex nt = TileAddWrap(r3r_plat_end, -r3r_plat_dx, -r3r_plat_dy);
				if (nt == INVALID_TILE || !IsCompatibleTrainStationTile(nt, r3r_plat_ref)) break;
				r3r_plat_end = nt;
			}
			r3r_plat_lo = r3r_plat_row_x ? (int)TileX(r3r_plat_end) : (int)TileY(r3r_plat_end);
		}
		bool r3r_plat_entered = false; ///< 本轮摸路已经踩进伙伴所在那段站台
		bool r3r_plat_seen_lo = false; ///< 同排、轴向坐标低于站台起点（从低侧接近）
		bool r3r_plat_seen_hi = false; ///< 同排、轴向坐标高于站台终点（从高侧接近）
		/* R3R (第 504 轮收口, REG-504-E, 玩家 2026-11-24 拍板 C-6/C-7):
		 * 「安全位」在本函数里只保留一个含义 —— **本车要去挂的目的地**。
		 *
		 * 这一刀同时否掉两块东西：
		 *  ① 终点例外（REG-399-C）：例外之所以存在，是因为原判据
		 *     (IsSafeWaitingPosition) 看不见「这格是我的目的地」这个维度 ——
		 *     它对会合点和一个无关的空道岔给出**完全相同**的答案。改用
		 *     「目的地即安全位」之后，会合点天然是安全位，"找不到最后一个
		 *     安全位"这种状态不会发生，例外连同它的 steps.size() 兜底初值
		 *     一起失去存在理由（例外加例外 = 意外）。
		 *  ② 单轨格限制（REG-504-A / M1）：M1 靠"必须单轨"来排除被误判成
		 *     线路尽头的道岔（现场 1457,1874）。玩家的判据更准 —— 道岔能否
		 *     当安全位的条件是"上面有没有我的等待列车"，不是"单轨/多轨"。
		 *     只订到目的地之后，中途格根本不参与安全位判定，M1 的尺子即不需要。
		 *
		 * 于是正向扫退化为一条规则：**逐格订，订到目的地为止，中途一律不截断**。
		 * 中段信号/道岔/站台都不再是截断点 —— 这正是挂接需要的语义：机车要
		 * 一路开到会合点合并，中途停下就自锁（REG-399-C 的原始推导）。
		 *
		 * 第三方占用仍由 ReserveSingleTrack 的失败分支兜住（KI-563 A：保留
		 * 已订格并原地返回），不会因为删掉安全位判据而多占别人的轨道。 */
		for (size_t i = 0; i < steps.size(); ++i) {
			const TileIndex stile = steps[i].first;
			const Trackdir stdir = steps[i].second;
			/* R3R (第 511 轮, KI-684 A): 站台硬边界，判据见函数开头。 */
			if (r3r_plat_ref != INVALID_TILE) {
				const int r3r_axial = r3r_plat_row_x ? (int)TileX(stile) : (int)TileY(stile);
				const int r3r_perp = r3r_plat_row_x ? (int)TileY(stile) : (int)TileX(stile);
				const bool r3r_same_row = (r3r_perp == r3r_plat_perp);
				/* 站台段内的格理论上不会进 steps（r3r_resv_path 明确排除站台格），
				 * 只有"整段跨过"分支会把会合点自身补进来。保留 on_piece 是为了让
				 * entered 仍有确切定义：踩上站台段的那一格。 */
				const bool r3r_on_piece = r3r_same_row && r3r_axial >= r3r_plat_lo && r3r_axial <= r3r_plat_hi;
				/* below/above 只认站台两端±8 格内的"贴边格"：同排但隔着几百格的
				 * 另一段线路不是接近侧，不能参与"整段跨过"判据（否则同 y 坐标的
				 * 远处线路会让跳格判据误触发）。跳格落点恰好是 hi+1 / lo-1。 */
				const bool r3r_below = r3r_same_row && r3r_axial < r3r_plat_lo && r3r_axial >= r3r_plat_lo - 8;
				const bool r3r_above = r3r_same_row && r3r_axial > r3r_plat_hi && r3r_axial <= r3r_plat_hi + 8;
				/* 判据 ①（同排整段跨过）：从低侧贴过站台、现在却已经跑到站台高侧之外
				 * （或反之），说明 TrackFollower 把整段站台一步跳过去了 —— 这一格已
				 * 经在站台外。 */
				const bool r3r_leaped = (r3r_below && r3r_plat_seen_hi) || (r3r_above && r3r_plat_seen_lo);
				/* 判据 ②（踩进去之后的任何越界）：第 514 轮把它写成 `entered` 单独
				 * 成立就停，既等于"第二次踩上站台就停"（错），又因为站台格被
				 * r3r_resv_path 排除而恒不可达（更错）。现在只保留正确语义：踩上
				 * 站台段之后，**任何**不在该段内的格都算越界 —— 换排、轴向越端都算。 */
				const bool r3r_off_piece = r3r_plat_entered && !r3r_on_piece;
				/* 判据 ③（换排拐出，REG-515-A）：现场越界形态是"从站台这一排拐到
				 * 相邻排再穿出去"（站台 y=1874 → 越界格 y=1873/1875/1876），此时
				 * 判据 ①② 的"同排"前提全部为假，一行都不会响。定义：已经在站台
				 * 自己那一排读到过贴边格（说明正在朝站台开），下一格却落到相邻排
				 * 且轴向仍落在站台±8 格范围内 —— 那是绕着站台走，不是进站。 */
				const bool r3r_adj_row = (r3r_perp == r3r_plat_perp - 1) || (r3r_perp == r3r_plat_perp + 1);
				const bool r3r_cross_row = r3r_adj_row
						&& (r3r_plat_seen_hi || r3r_plat_seen_lo)
						&& r3r_axial >= r3r_plat_lo - 8 && r3r_axial <= r3r_plat_hi + 8;
				if (r3r_leaped || r3r_off_piece || r3r_cross_row) {
					/* 不订这一格，就地收尾：booked 里已经是站台内/站台前的格，调用方
					 * （booked < steps.size()）会把预留终点收到最后一格已订。 */
					break;
				}
				if (r3r_on_piece) r3r_plat_entered = true;
				if (r3r_below) r3r_plat_seen_lo = true;
				if (r3r_above) r3r_plat_seen_hi = true;
			}
			this->ReserveSingleTrack(stile, stdir);
			if (this->res_fail_tile != INVALID_TILE) {
				/* KI-563（玩家拍板 A，2026-11-06 第 393 轮）：预留粒度完全按原生 PBS
				 * ——订到第一个失败格即停，**保留**已订上的格，不再整批回滚。
				 *
				 * 原生本来就是"订一段、走一段、在信号或他人预留前停、下一 tick 续订"；
				 * 整批回滚会让列车在他人预留/信号前一动不动（第 392 轮现场 533 次
				 * CPL-RES-FAIL、CPL-RESERVE found=0 booked=0），比原生更死。
				 * 有格可走就算成功，剩余部分由下一次 TryReservePath 重新摸路续订
				 * （已订格对自己视为成功，见 pbs.cpp 的 KI-361 自订豁免）。 */
				if (booked > 0) {
					/* 与全成功路径一致：已订的轨道要让 YAPF 缓存失效，否则下一 tick
					 * 的寻路仍看见"未预留"。 */
					YapfNotifyTrackLayoutChange(INVALID_TILE, INVALID_TRACK);
					return true;
				}
				return false;
			}
			++booked;
			/* R3R (第 504 轮收口, REG-504-E): 目的地即终点，且是**唯一**的终点。
			 *
			 * 本格是摸路的最后一格 —— rp()/reach() 摸到会合点即停，steps.back()
			 * 就是车底前沿那一格，调用方（:2142 一带）也已经先把预留终点设成它。
			 * 订上它之后立即结束，不再做任何"安全位"判定：
			 *
			 *  · 中段信号不再截断。原生 PBS 按"第一个安全位"收尾是对的，因为
			 *    驾驶侧下一 tick 从车头重算、能自己往前长；挂接预留是一次性摸
			 *    完整条路再订，中途停下就自锁（REG-399-C 的原始推导）。
			 *  · 中段道岔/站台不再需要任何排除。M1 的单轨尺子是用来防"道岔被
			 *    误判成线路尽头"的，现在中段根本不判，尺子自然不需要。
			 *  · 不再有"最后一个安全位"的反向扫描，也就不存在"遍寻不着 ⇒ 兜底
			 *    订满"这条把异常当常态的路径（玩家口径：例外加例外 = 意外）。
			 *
			 * 判在**订成功之后**：目的地格自己必须被订下（机车要开进去贴住车底）。
			 * 若它被第三方或车底占着，上面的 KI-563 A 分支会保留已订格并就地
			 * 返回，与原生 PBS 的粒度一致。
			 *
			 * 因为这里 break 时 booked 已包含最后一格，调用方的
			 * `booked < steps.size()` 收缩分支不会触发，预留终点保持在会合点。 */
			if (i + 1 == steps.size()) {
				stopped_at_goal = true;
				break;
			}
		}
		/* R3R (REG-359-K 探针, 只读): 成功时列出本次实际订下的格序，用来回答
		 * "第 5 次 booked=6 究竟订了哪 6 格、有没有覆盖 36,12/37,12"。
		 *
		 * R3R (第 504 轮收口): `term_exempt=` 字段已删除（终点例外机制整体不再
		 * 存在）。保留 `stop_safe=` 只为兼容既有判读，它与新的 `goal=` 现在
		 * 同义 —— 都是"本轮预留是否在目的地收尾"。因为正常路径恒在最后一格
		 * break，健康形态是 `total=N booked=N stop_safe=1 goal=1`。 */
		if (!steps.empty()) YapfNotifyTrackLayoutChange(INVALID_TILE, INVALID_TRACK);
		/* 修法 D 起，"第一个安全位就被别人占着"会在**一格都没订**的情况下走到这里
		 * （第 394 轮的写法总是先订再判，故 booked 必 >= 1）。此时必须如实报失败，
		 * 否则调用方会把整条摸路当成已预留、只把终点收到会合点（r3r_booked=0 时
		 * 连收缩都不做），再次出现 "reserved=1 而 booked=0" 的空真。 */
		return booked > 0;
	}

	inline void SetReservationTarget(Node *node, TileIndex tile, Trackdir td)
	{
		this->res_dest_node = node;
		this->res_dest_tile = tile;
		this->res_dest_td = td;
	}

	/**
	 * Check the node for a possible reservation target.
	 * @param node The node to check.
	 * Return true if found.
	 */
	inline bool FindSafePositionOnNode(Node *node)
	{
		dbg_assert(node->parent != nullptr);

		if (!node->IterateTiles(Yapf().GetVehicle(), Yapf(), *this, &CYapfReserveTrack<Types>::FindSafePositionProc)) {
			this->res_dest_node = node;
			return true;
		}
		return false;
	}


	/* R3R（第 528 轮, M1）：CheckSafePositionOnNode() 与
	 * CheckSafePositionOnNodeTo() 已删除 —— 它们是 FindSafeCouplePositionProc() 的两个
	 * 调用外壳（一个逐节点判、一个"判到 stop_tile 为止"）。回溯层不再预判可达性，
	 * 见文件上方 FindSafeCouplePositionProc 删除处与挂接回溯循环处的说明。 */
	/** Find a reservation target on the path ending at this node. */
	void FindSafePositionOnSafePositionNodes()
	{
		/* R3R（第 531 轮, R-531-A + 修法 C）：预留边界 = min(安全位, 目的地)。
		 *
		 * 原生只在这里停下：沿 safe_position_nodes（顺序 = 起点→目标）找第一个
		 * "含不安全格"的节点，把 res_dest_node 改写到它。对普通订单这是"铺到下一个
		 * 安全位、开过去、再续铺"。
		 *
		 * 挂接订单的目的地（会合点）按定义可能不安全。若会合点比第一个安全位更靠前，
		 * 原生会把预留停在会合点之前，机车永远贴不上。所以：先沿同一条顺序逐格走，
		 * 谁先出现就停在谁 —— 先遇到会合点 ⇒ 停在会合点（= 目的地）；先遇到不安全格
		 * ⇒ 走原生逻辑（= 安全位）。二者都不出现 ⇒ 不截断（整条到目标）。
		 *
		 * 只对挂接生效：R3RMeetTile() 在其余目的地类里恒 INVALID_TILE。 */
		const TileIndex r3r_meet = Yapf().R3RMeetTile();
		const auto &safe_position_nodes = CYapfReserveTrackSafePositionNodes<Node>::safe_position_nodes;

		if (r3r_meet != INVALID_TILE) {
			for (auto it = safe_position_nodes.rbegin(); it != safe_position_nodes.rend(); ++it) {
				bool r3r_meet_here = false;
				(*it)->template IterateTiles<CYapfReserveTrack<Types>>(Yapf().GetVehicle(), Yapf(), [&](TileIndex t, Trackdir) -> bool {
					if (t == r3r_meet) { r3r_meet_here = true; return false; }
					return true;
				});
				if (r3r_meet_here) {
					/* 先遇到会合点：停在它所在节点，且不再往后找安全位。 */
					this->res_dest_node = *it;
					this->res_dest_tile = r3r_meet;
					this->res_dest_td = (*it)->GetLastTrackdir();
					return;
				}
				if (this->FindSafePositionOnNode(*it)) {
					return;
				}
			}
			return;
		}

		for (auto it = safe_position_nodes.rbegin(); it != safe_position_nodes.rend(); ++it) {
			if (this->FindSafePositionOnNode(*it)) return;
		}
	}

	/**
	 * Try to reserve the path till the reservation target.
	 *
	 * R3R (第 503 轮): the old third parameter `unsafe_pos` was one boolean doing three
	 * unrelated jobs (skip the endpoint test / do not roll back on a failed tile / do
	 * not feed the answer book), which is why the couple path could not be made atomic
	 * without also losing its answer-book opt-out. It is now three explicit flags.
	 *
	 * @param target End location of the reservation.
	 * @param origin Start location of the reservation.
	 * @param atomic All-or-nothing: on the first tile that cannot be booked, undo
	 *        everything this call reserved and return \c false. The couple path used to
	 *        pass `unsafe_pos=true` (i.e. non-atomic), and that is exactly what produced
	 *        "half a path reserved, then the train is sent down an unreserved branch".
	 * @param check_target_free Run the endpoint test (IsWaitingPositionFree) first. The
	 *        couple path can pass \c true now that pbs.cpp treats the pair partner's own
	 *        reservation as air there; it used to have to skip the test because its
	 *        destination always lies *on* the partner.
	 * @param record_answer Push the walked tiles into the answer book (main pathfinding
	 *        only; the couple path keeps its own two-pass walk).
	 * @return \c true iff the path could be reserved.
	 */
	bool TryReservePath(PBSTileInfo *target, TileIndex origin, bool atomic = true, bool check_target_free = true, bool record_answer = true)
	{
		/* R3R (KI-207): every pathfinder-made reservation passes through here, so
		 * record which train is booking.
		 *
		 * R3R (第 243 轮, REG-243-M): this used to pass nullptr and inherit the
		 * caller's phase ("choose-track"), which made a release made *inside* YAPF
		 * indistinguishable from one made by the caller *after* YAPF returned -- both
		 * printed the same phase. It now names its own phase so the two separate.
		 * No behaviour change, only a new log tag. */
		R3RResvPhaseGuard r3r_phase("yapf-resv", R3RResvActorID(Yapf().GetVehicle()));
		this->r3r_air_path.clear();
		this->r3r_written_path.clear();
		this->res_fail_tile = INVALID_TILE;
		this->origin_tile = origin;
		/* R3R (答案本): 本次铺预留的逐格序列，成功收尾时由 R3RAnswerCommit() 取走。 */
		_r3r_answer_build.clear();
		/* R3R (第 342 轮, ε-A): 每次预留尝试从"无自锁"开始，避免陈旧记录 */
		R3RClearSelfLock();

		if (target != nullptr) {
			target->tile = this->res_dest_tile;
			target->trackdir = this->res_dest_td;
			target->okay = false;
		}

		/* Don't bother if the target is reserved. */
		PBSWaitingPositionRestrictedSignalState restricted_signal_state;
		restricted_signal_state.defer_test_if_slot_conditional = true;
		if (check_target_free && !IsWaitingPositionFree(Yapf().GetVehicle(), this->res_dest_tile, this->res_dest_td, false, &restricted_signal_state)) return false;

		/* The temporary slot state only needs to be pushed to the stack (i.e. activated) on first use */
		static TraceRestrictSlotTemporaryState temporary_slot_state;
		assert(temporary_slot_state.IsEmpty() && !temporary_slot_state.IsActive());

		struct IntermediaryTraceRestrictSignalInfo {
			const TraceRestrictProgram *prog;
			TileIndex tile;
			Trackdir trackdir;
			bool front_side;
		};
		/* Nodes are iterated in reverse order (from the target), but tiles within the node are iterated in forward order (towards the target).
		 * intermediary_restricted_signals is in reverse order, (the first signal to evaluate at the end).
		 */
		static std::vector<IntermediaryTraceRestrictSignalInfo> intermediary_restricted_signals;
		intermediary_restricted_signals.clear();

		for (Node *node = this->res_dest_node; node->parent != nullptr; node = node->parent) {
			const size_t intermediary_restricted_signals_current_size = intermediary_restricted_signals.size();
			node->template IterateTiles<CYapfReserveTrack>(Yapf().GetVehicle(), Yapf(), [&](TileIndex tile, Trackdir td) -> bool {
				/* Cheapest tests first */
				if (IsTileType(tile, TileType::Railway) && HasSignals(tile) && IsRestrictedSignal(tile) && HasSignalOnTrack(tile, TrackdirToTrack(td))) {
					const bool front_side = HasSignalOnTrackdir(tile, td);

					TraceRestrictProgramActionsUsedFlags au_flags = TRPAUF_SLOT_ACQUIRE;
					if (front_side) {
						/* Passing through a signal from the front side */
						au_flags |= TRPAUF_WAIT_AT_PBS;
					}

					const TraceRestrictProgram *prog = GetExistingTraceRestrictProgram(tile, TrackdirToTrack(td));
					if (prog != nullptr && prog->actions_used_flags & au_flags) {
						/* Insert at intermediary_restricted_signals_current_size, such that if there are multiple signals for this node, they end up in reverse order */
						intermediary_restricted_signals.insert(intermediary_restricted_signals.begin() + intermediary_restricted_signals_current_size, { prog, tile, td, front_side });
					}
				}

				const bool r3r_tok = this->ReserveSingleTrack(tile, td);
				/* R3R (答案本): 只记主寻路这条路径的格；挂接寻路(record_answer=false)不参与。 */
				if (r3r_tok && record_answer) _r3r_answer_build.push_back(R3RAnswerStep{tile, td});
				return r3r_tok;
			});
			if (atomic && this->res_fail_tile != INVALID_TILE) {
				/* Reservation failed, undo. */
				Node *fail_node = this->res_dest_node;
				TileIndex stop_tile = this->res_fail_tile;
				do {
					/* If this is the node that failed, stop at the failed tile. */
					this->res_fail_tile = fail_node == node ? stop_tile : INVALID_TILE;
					fail_node->IterateTiles(Yapf().GetVehicle(), Yapf(), *this, &CYapfReserveTrack<Types>::UnreserveSingleTrack);
				} while (fail_node != node && (fail_node = fail_node->parent) != nullptr);

				if (temporary_slot_state.IsActive()) temporary_slot_state.PopFromChangeStackRevertTemporaryChanges(Yapf().GetVehicle()->index);
				return false;
			}
		}

		auto undo_reservation = [&]() {
			for (Node *node = this->res_dest_node; node->parent != nullptr; node = node->parent) {
				node->IterateTiles(Yapf().GetVehicle(), Yapf(), *this, &CYapfReserveTrack<Types>::UnreserveSingleTrack);
			}
			if (temporary_slot_state.IsActive()) temporary_slot_state.PopFromChangeStackRevertTemporaryChanges(Yapf().GetVehicle()->index);
		};

		/* Iterate in reverse order */
		for (auto iter = intermediary_restricted_signals.rbegin(); iter != intermediary_restricted_signals.rend(); ++iter) {
			extern TileIndex VehiclePosTraceRestrictPreviousSignalCallback(const Train *v, const void *, TraceRestrictPBSEntrySignalAuxField mode);

			TraceRestrictProgramInput input(iter->tile, iter->trackdir, &VehiclePosTraceRestrictPreviousSignalCallback, nullptr);
			if (iter->prog->actions_used_flags & TRPAUF_SLOT_ACQUIRE) {
				input.permitted_slot_operations = TRPISP_ACQUIRE_TEMP_STATE;

				if (!temporary_slot_state.IsActive()) {
					/* The temporary slot state needs to be be pushed because permission to use it is granted by TRPISP_ACQUIRE_TEMP_STATE */
					temporary_slot_state.PushToChangeStack();
				}
			}

			TraceRestrictProgramResult out;
			iter->prog->Execute(Yapf().GetVehicle(), input, out);
			if (iter->front_side && out.flags & TRPRF_WAIT_AT_PBS) {
				/* Wait at PBS is set, take this as waiting at the start signal */
				undo_reservation();
				return false;
			}
		}

		if (restricted_signal_state.deferred_test) {
			/* The IsWaitingPositionFree restricted signal test was deferred due to possible slot changes during reservation, test it now */
			if (!IsWaitingPositionFreeTraceRestrictExecute(restricted_signal_state.prog, Yapf().GetVehicle(), restricted_signal_state.tile, restricted_signal_state.trackdir)) {
				/* Target is reserved, undo reservation */
				undo_reservation();
				return false;
			}
		}

		/* This must be done before calling TraceRestrictExecuteResEndSlot */
		TraceRestrictSlotTemporaryState::ClearChangeStackApplyAllTemporaryChanges(Yapf().GetVehicle());

		restricted_signal_state.TraceRestrictExecuteResEndSlot(Yapf().GetVehicle());

		if (target != nullptr) target->okay = true;

		if (Yapf().CanUseGlobalCache(*this->res_dest_node)) {
			YapfNotifyTrackLayoutChange(INVALID_TILE, INVALID_TRACK);
		}

		return true;
	}

	/**
	 * R3R (答案本, 2026-11-09): 照抄上一次 A* 算出来的路径，逐格铺预留，不跑搜索。
	 *
	 * 等价性的全部依据有两条：
	 *   1. A* 无随机项 —— 地图（轨道/信号/别人的预留）不变则答案必然相同；
	 *   2. 铺预留本身就是校验 —— 抄的过程仍走 ReserveSingleTrack，
	 *      订不上即答案已失效，不需要额外的失效通知机制。
	 *
	 * 安全边界：只抄到"答案段内最后一个岔路之前"。岔路 = 该格有多条轨道可走，
	 * 那里才是真正的决策点，一律留给 A*（见备忘 §17.4）。
	 *
	 * 为什么必须放在 CYapfReserveTrack 而不是派生类 CYapfFollowRailT：
	 * ReserveSingleTrack / origin_tile / res_fail_tile / res_dest_* 都是本类
	 * private 成员，派生类看不见（第一版写在派生类里，编译报 C2248）。
	 *
	 * @return true 表示已铺好预留，调用方应直接返回 first_td 而不进 YAPF。
	 */
	bool R3RAnswerReplay(const Train *v, const PBSTileInfo &origin, PBSTileInfo *target, TileIndex *dest, Trackdir *first_td)
	{
		/* 开 desync/yapfdesync 调试时会同一场景跑两遍做逐节点比对，此时一律走原生
		 * 寻路，保证两次调用的行为与改前逐字相同，不受答案本影响。
		 * R3R (第 526 轮, KI-695): 联机时同理走原生寻路，见上方 _networking 那段说明。 */
		if (_networking || GetDebugLevel(DebugLevelID::yapfdesync) >= 1 || GetDebugLevel(DebugLevelID::desync) >= 2) return false;

		/* 车必须由调用方传入，绝不能用 Yapf().GetVehicle()：本函数跑在 FindPath() 之前，
		 * 基类的 vehicle 成员此刻还没赋值（yapf_base.hpp:163 只在 FindPath 里写），
		 * 首次寻路就是 nullptr。第 409 轮崩溃正是这里解引用 nullptr + 0x38：
		 * crash-20261108T164103Z.log 栈 [00] PoolID<VehicleIDTag>::base [01] R3RAnswerReplay。 */
		assert(v != nullptr);
		const Train *const veh = v;
		const uint32_t key = veh->index.base();
		if (veh->current_order.IsType(OT_GOTO_COUPLE)) return false; // 挂接寻路有独立语义，不抄答案

		auto it = _r3r_answer_steps.find(key);
		if (it == _r3r_answer_steps.end()) return false;
		const std::vector<R3RAnswerStep> &steps = it->second;

		/* 换单是唯一"车的物理状态分毫未变、答案却指向别处"的失效场景：origin 照样能
		 * 定位（车就停在旧路径上）、轨道照样能订上，于是一路开到旧目的地。记录时存的是
		 * 当时的订单目的地 v->dest_tile，这里比一次即可，且不依赖任何外部通知
		 * （玩家改单、自动推进到下一条单、条件单跳转都可能不经过 InvalidateVehicleOrder）。 */
		const auto dit = _r3r_answer_dest.find(key);
		if (dit == _r3r_answer_dest.end() || dit->second != veh->dest_tile) {
			R3RAnswerDrop(veh->index, "dest-changed");
			return false;
		}

		/* 车辆可能停在上次答案段的中间，故按 (tile, td) 在答案里定位。
		 * 定位不到（换道/掉头/被挪走）即作废，回落原生寻路。 */
		size_t idx = steps.size();
		for (size_t i = 0; i < steps.size(); i++) {
			if (steps[i].tile == origin.tile && steps[i].td == origin.trackdir) { idx = i; break; }
		}
		if (idx >= steps.size() || idx + 1 >= steps.size()) {
			R3RAnswerDrop(veh->index, "origin-not-in-answer");
			return false;
		}

		R3RResvPhaseGuard r3r_phase("yapf-answer", R3RResvActorID(veh));
		this->r3r_air_path.clear();
		this->res_fail_tile = INVALID_TILE;
		this->res_fail_td = INVALID_TRACKDIR;
		this->origin_tile = origin.tile;
		/* ReserveSingleTrack() 的返回值是 "tile != res_dest_tile || td != res_dest_td"，
		 * 而复刻路径从不调用 SetReservationTarget()，必须显式清掉上一轮的残留目标，
		 * 否则恰好抄到同一格时会被误判成"预订失败"。 */
		this->res_dest_tile = INVALID_TILE;
		this->res_dest_td = INVALID_TRACKDIR;

		size_t booked = 0;
		size_t last = idx;
		bool hit_choice = false;
		for (size_t i = idx + 1; i < steps.size(); i++) {
			if (!this->ReserveSingleTrack(steps[i].tile, steps[i].td, veh)) break;
			/* 站台分支订不上时只在 res_fail_tile 上留痕、返回值仍是 true，
			 * 必须在这里补一次检查，否则会把失败当成功继续往下订。 */
			if (this->res_fail_tile != INVALID_TILE) break;
			++booked;
			last = i;
			/* 订完这一格后若它自己就是岔路格，就地收手：岔路之后的走向是决策，不作数。 */
			const bool plain = IsTileType(steps[i].tile, TileType::Railway) && IsPlainRail(steps[i].tile);
			if (plain && KillFirstBit(GetTrackBits(steps[i].tile)) != TRACK_BIT_NONE) { hit_choice = true; break; }
		}

		if (booked == 0) {
			/* 一格都没订上：答案已失效，交给 A* 重算（本 tick 不重复尝试）。 */
			R3RAnswerDrop(veh->index, "nothing-booked");
			return false;
		}

		if (target != nullptr) {
			target->tile = steps[last].tile;
			target->trackdir = steps[last].td;
			target->okay = true;
		}
		if (dest != nullptr) *dest = steps[last].tile;
		/* 返回值语义 = "下一格上要走的 trackdir"（原生取根节点第一个子节点的
		 * trackdir），不是 origin 格自己的出口方向 —— 故取第一格抄到的步。 */
		*first_td = steps[idx + 1].td;
		++_r3r_answer_hit_count[key];
		return true;
	}

	static void stDesyncCheck(Tpf &pf1, Tpf &pf2, const char *name, bool check_res)
	{
		Node *n1 = pf1.GetBestNode();
		Node *n2 = pf2.GetBestNode();
		uint depth = 0;
		for (;;) {
			if ((n1 != nullptr) != (n2 != nullptr)) {
				Debug(desync, 0, "{}: node nonnull state at {} = [{}, {}]", name, depth, (n1 != nullptr), (n2 != nullptr));
				DumpState(pf1, pf2);
				return;
			}
			if (n1 == nullptr) break;

			if (n1->GetTile() != n2->GetTile()) {
				Debug(desync, 0, "{} tile mismatch at {} = [0x{:X}, 0x{:X}]", name, depth, n1->GetTile(), n2->GetTile());
				DumpState(pf1, pf2);
				return;
			}
			if (n1->GetTrackdir() != n2->GetTrackdir()) {
				Debug(desync, 0, "{} trackdir mismatch at {} = [0x{:X}, 0x{:X}]", name, depth, n1->GetTrackdir(), n2->GetTrackdir());
				DumpState(pf1, pf2);
				return;
			}
			n1 = n1->parent;
			n2 = n2->parent;
			depth++;
		}

		if (check_res && (pf1.res_dest_tile != pf2.res_dest_tile || pf1.res_dest_td != pf2.res_dest_td)) {
			Debug(desync, 0, "{} reservation target mismatch = [(0x{:X}, {}), (0x{:X}, {})]", name, pf1.res_dest_tile, pf1.res_dest_td, pf2.res_dest_tile, pf2.res_dest_td);
			DumpState(pf1, pf2);
			return;
		}
	}
};

template <class Types>
class CYapfFollowAnyDepotRailT {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type
	typedef typename Node::Key Key; ///< key to hash tables

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfBaseT::PfFollowNodeFunc */
	inline void PfFollowNode(Node &old_node)
	{
		const Train *v = Yapf().GetVehicle();
		TrackFollower follower(v);
		/* R3R（第 531 轮, KI-714）：挂接寻路必须**站台逐格**，否则会合点落不到。
		 *
		 * 舞台：R-531-A 把挂接的 TfollowT 换成原生 CYapfFollowRailT 之后，旧
		 * CYapfFollowCoupleRailT::PfFollowNode 里那句 `F.platform_leap = false;` 就没人执行了。
		 * 于是 CFollowTrackT::CanEnterNewTile()（follow_track.hpp:417）在站台上一步跨到远端，
		 * 节点末格直接落在站台另一端，而 PfDetectDestination(Node&) 只看 node->GetLastTile()。
		 *
		 * 现场后果（build\R3R_debug.log，2026-11-30 05:15:08，veh=66）：
		 *   MEET-CHK veh=66 meet=1438,1874 stn=1        <- 会合点 1438 是站台格
		 *   CPL-RESV-END ... resvEnd=1424,1874          <- 预留却铺到 1424（钻进车底 14 格）
		 * 因为 KI-687 的同排兜底（meet_unreachable_in_platform）对整排都成立，
		 * 跳段后落到 1424 一样判"到达" ⇒ 机车越过会合点继续开 = 玩家报的"偏离预留"。
		 *
		 * 只对挂接生效：R3RMeetActive() 在其余目的地类里恒 false，普通寻路逐字不变。 */
		if (Yapf().R3RMeetActive()) follower.platform_leap = false;
		if (old_node.flags_u.flags_s.reverse_pending && old_node.segment->end_segment_reason.Any({EndSegmentReason::SafeTile, EndSegmentReason::Depot, EndSegmentReason::DeadEnd})) {
			Node *rev_node = &old_node;
			uint length = 0;
			while (rev_node && !rev_node->segment->end_segment_reason.Test(EndSegmentReason::Reverse)) {
				length += rev_node->GetNodeLength(v, Yapf(), *this);
				rev_node = rev_node->parent;
			}
			if (rev_node && length >= v->gcache.cached_total_length) {
				if (follower.Follow(rev_node->GetLastTile(), ReverseTrackdir(rev_node->GetLastTrackdir()))) {
					Yapf().AddMultipleNodes(&old_node, follower, [&](Node &n) {
						n.flags_u.flags_s.reverse_pending = false;
						n.flags_u.flags_s.teleport = true;
					});
				}
				return;
			} else if (old_node.segment->end_segment_reason.Any({EndSegmentReason::Depot, EndSegmentReason::DeadEnd})) {
				return;
			}
		}
		if (follower.Follow(old_node.GetLastTile(), old_node.GetLastTrackdir())) {
			Yapf().AddMultipleNodes(&old_node, follower);
		}
	}

	/** @copydoc CYapfBaseT::TransportTypeCharFunc */
	inline char TransportTypeChar() const
	{
		return 't';
	}

	static FindDepotData stFindNearestDepotTwoWay(const Train *v, TileIndex t1, Trackdir td1, TileIndex t2, Trackdir td2, int max_penalty, int reverse_penalty)
	{
		Tpf pf1;
		/*
		 * With caching enabled it simply cannot get a reliable result when you
		 * have limited the distance a train may travel. This means that the
		 * cached result does not match uncached result in all cases and that
		 * causes desyncs. So disable caching when finding for a depot that is
		 * nearby. This only happens with automatic servicing of vehicles,
		 * so it will only impact performance when you do not manually set
		 * depot orders and you do not disable automatic servicing.
		 */
		if (max_penalty != 0) pf1.DisableCache(true);
		FindDepotData result1 = pf1.FindNearestDepotTwoWay(v, t1, td1, t2, td2, max_penalty, reverse_penalty);

		if (GetDebugLevel(DebugLevelID::yapfdesync) > 0 || GetDebugLevel(DebugLevelID::desync) >= 2) {
			Tpf pf2;
			pf2.DisableCache(true);
			FindDepotData result2 = pf2.FindNearestDepotTwoWay(v, t1, td1, t2, td2, max_penalty, reverse_penalty);
			if (result1.tile != result2.tile || (result1.reverse != result2.reverse)) {
				Debug(desync, 0, "CACHE ERROR: FindNearestDepotTwoWay() = [{}, {}]",
						result1.tile != INVALID_TILE ? "T" : "F",
						result2.tile != INVALID_TILE ? "T" : "F");
				DumpState(pf1, pf2);
			}
		}

		return result1;
	}

	inline FindDepotData FindNearestDepotTwoWay(const Train *v, TileIndex t1, Trackdir td1, TileIndex t2, Trackdir td2, int max_penalty, int reverse_penalty)
	{
		/* set origin and destination nodes */
		Yapf().SetOrigin(t1, td1, t2, td2, reverse_penalty);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(true);
		Yapf().SetDestination(v);
		Yapf().SetMaxCost(max_penalty);

		/* find the best path */
		if (!Yapf().FindPath(v)) return FindDepotData();

		/* Some path found. */
		Node *n = Yapf().GetBestNode();

		/* walk through the path back to the origin */
		Node *node = n;
		while (node->parent != nullptr) {
			node = node->parent;
		}

		/* if the origin node is our front vehicle tile/Trackdir then we didn't reverse
		 * but we can also look at the cost (== 0 -> not reversed, == reverse_penalty -> reversed) */
		return FindDepotData(n->GetLastTile(), n->cost, node->cost != 0);
	}
};

/**
 * R3R: does the waiting consist's tile (target) lie on the station stretch the
 * TrackFollower skipped over in its last step?
 *
 * A rail TrackFollower jumps from the platform entry tile straight to the far
 * end of the platform in a single step (CFollowTrackT::CanEnterNewTile), so a
 * consist parked on the platform would be skipped entirely. The exact stretch
 * is reconstructible from the follower's own state: it starts one step from
 * old_tile in the follower's exit direction and covers tiles_skipped + 1 tiles,
 * ending on new_tile.
 *
 * A previous version scanned along the platform axis in *both* directions with
 * a pure coordinate comparison, unbounded by the follower's real step, so any
 * tile that merely shared the axis line - e.g. the consist standing at another
 * station on the same row/column - was mistaken for the skipped target. That
 * produced a bogus "already reached" result and, in the tracer below, a
 * departure direction (and reservation) leading away from the consist.
 *
 * @param old_tile      Tile the follower started from.
 * @param new_tile      Tile the follower landed on (far end of the platform).
 * @param exitdir       Direction of travel used by the follower.
 * @param tiles_skipped Number of tiles the follower jumped over.
 * @param target        Tile to look for on the skipped stretch.
 * @return true iff target lies on the tiles the follower skipped over.
 */
static bool R3RSkippedStationStretchContains(TileIndex old_tile, TileIndex new_tile, DiagDirection exitdir, int tiles_skipped, TileIndex target)
{
	if (tiles_skipped <= 0 || !IsValidDiagDirection(exitdir)) return false;
	const TileIndexDiff step = TileOffsByDiagDir(exitdir);
	TileIndex t = old_tile;
	for (int i = 0; i <= tiles_skipped; ++i) {
		t += step;
		/* Every skipped tile belongs to the same platform; anything else means
		 * the follower did not leap a station and the stretch is not valid. */
		if (!IsRailStationTile(t)) return false;
		if (t == target) return true;
		if (t == new_tile) break;
	}
	return false;
}

/**
 * Follow class for the "couple pathfinder": standard rail following used to
 * search for the nearest waiting consist (see CYapfDestinationTrainRailT).
 */
template <class Types>
class CYapfFollowCoupleRailT : public CYapfReserveTrack<Types> {
public:
	typedef typename Types::Tpf Tpf;                     ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node;        ///< this will be our node type
	typedef typename Node::Key Key;                      ///< key to hash tables

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfBaseT::PfFollowNodeFunc */
	inline void PfFollowNode(Node &old_node)
	{
		/* R3R: a depot tile is a dead end - never extend a path through it. */
		if (IsRailDepotTile(old_node.GetLastTile()) && old_node.parent != nullptr) return;
		TrackFollower F(Yapf().GetVehicle(), Yapf().GetCompatibleRailTypes());
		/* R3R（KI-676）：挂接寻路必须逐格走站台。默认的 TrackFollower 一进站台就整段跳到站台
		 * 末端（follow_track.hpp 的 platform leap），会合点（如 1439,1874）因此从不成为节点，
		 * 精确格判定永远 found=0。这里关掉跳跃，只作用于挂接寻路。 */
		F.platform_leap = false;
		/* R3R（KI-676 诊断 S5-cpp）：只对 y=1874、x∈[1436,1446] 这一排定点取证。
		 * 放在 .cpp 而不是 yapf_destrail.hpp，是因为本树的 ninja 不跟踪头文件依赖
		 * （KI-15），改头文件必须全量重编，改 .cpp 只重编本 TU。 */
		const TileIndex ot = old_node.GetLastTile();
		const TileIndex kt = old_node.GetKey().tile;
		const bool probe_geo = (TileY(ot) == 1874 && TileX(ot) >= 1436 && TileX(ot) <= 1446);
		const bool probe = (TileY(kt) == 1874 && TileX(kt) >= 1436 && TileX(kt) <= 1446);
		static bool r3r_pfx_geo_dumped = false;
		if (probe_geo && !r3r_pfx_geo_dumped) {
			r3r_pfx_geo_dumped = true;
		}
		const bool pfx_ok = F.Follow(old_node.GetLastTile(), old_node.GetLastTrackdir());
		if (probe) {
			static uint32_t r3r_pfx_seen[16] = {0};
			const uint px = TileX(kt) - 1436;
			if (px < 16 && r3r_pfx_seen[px] < 3) {
				++r3r_pfx_seen[px];
			}
		}
		if (pfx_ok) {
			Yapf().AddMultipleNodes(&old_node, F);
		}
	}

	/** @copydoc CYapfBaseT::TransportTypeCharFunc */
	inline char TransportTypeChar() const
	{
		return 't';
	}

	static Trackdir stFindNearestCoupleTrain(const Train *v, bool dont_reserve)
	{
		/* Create pathfinder instance */
		Tpf pf1;
		/* R3R（第 531 轮, R-531-B = C-2）：不再 DisableCache。
		 * 旧理由（第 503 轮前"目的地会漂、同 tick 两次结果不一致"）在 P0 把目的地
		 * 钉成快照单格之后已不成立；段缓存只是成本模型缓存，与可达性判定无关。
		 * 本函数仅为回退路径保留（新入口走 YapfTrainCoupleChooseTrack）。 */
		return pf1.FindNearestCoupleTrain(v, dont_reserve);
	}

	Trackdir FindNearestCoupleTrain(const Train *v, bool dont_reserve)
	{
		/* R3R (KI-207): this is the GOTO_COUPLE pathfinder -- it books the route the
		 * loco drives to the waiting consist. Name it for the reservation trace. */
		R3RResvPhaseGuard r3r_phase("yapf-couple", R3RResvActorID(v));
		/* R3R (第 571 轮续, KI-789): 只有挂接寻路器可以享"伙伴的位是空气"。
		 * 普通行驶预留（phase=yapf-resv / controller）得到它时，会把自家预留一路铺进
		 * 等待着的那列车独占的整段站台然后整批回滚 —— 第 570 轮日志里 249 次/轮。 */
		struct R3RCouplePfScope {
			R3RCouplePfScope() { R3RSetCouplePfReserving(true); }
			~R3RCouplePfScope() { R3RSetCouplePfReserving(false); }
		} r3r_couple_pf_scope;
		PBSTileInfo origin = PBSTileInfo(v->tile, v->GetVehicleTrackdir(), false);
		/* Set origin and destination. */
		Yapf().SetOrigin(origin.tile, origin.trackdir);

		/* R3R (第 386 轮, KI-551): 「等待区路点预留截断」（KI-429）已整机制删除。
		 *
		 * 玩家 2026-11-02 拍板：该机制在现场表现为"无条件把预留在路点截止"，
		 * 不再修补条件判断，直接删除。此处原先会调用
		 * R3RShouldCutCoupleAtWaitPoint() 并用 SetCoupleWaitCut() 把 YAPF 的
		 * 终点集合收窄到等待区路点；现在终点判定回到普通口径
		 * （站台/车库 + 已有预留），挂接寻路可以一路铺到目标车底。
		 *
		 * 注意：R3RShouldCutCoupleAtWaitPoint() 本体保留，它仍被"等待区路点
		 * 头停车"与"越墙判定"使用，与预留无关。 */

		/* R3R (第 346 轮续, KI-516): 每次挂接寻路先清"被第三方车挡"标志，
		 * 只有下面回溯阶段的 CPL-SAFE-FAIL 才会重新置位。 */
		_r3r_couple_path_blocked = false;

		Yapf().SetDestination(v);

		const bool path_found = Yapf().FindPath(v);
		if (!path_found) return INVALID_TRACKDIR;

		/* Found a destination, set as reservation target. */
		Node *pNode = Yapf().GetBestNode();
		/* R3R: route to the consist head car itself instead of the platform dest tile -
		 * the platform dest may sit on the far side of the consist, making the path
		 * cut straight through it. */
		TileIndex consist_head_tile = INVALID_TILE;
		bool best_on_consist = false;
		/* R3R（第 502 轮, S4, KI-676）：静态终点接管。
		 *
		 * 配对锁一旦建立，"会合点在哪"就只由车底自身决定，与"best 格上是谁"无关。
		 * 因此先读 S2b 快照（O(1) 纯比较），命中就整块跳过下面的动态解析：
		 *   反查 GetTrainForReservation 的预留主人 → 排除自己（KI-432）→
		 *   扫格上别的链 → 按曼哈顿距离选近端（KI-200）。
		 *
		 * 那套动态解析存在的唯一理由是"终点动态"（不知道车底是谁，只能从地图上
		 * 猜）。快照失效时（无配对锁 / 车底已不在站台 / 被移走）它原样保留作回退，
		 * 所以本次是"静态优先、动态兜底"，不存在删掉既有补丁分支的风险。
		 *
		 * best_on_consist 仍必须算：YAPF 若停在车底自己占着的那一格，路径终点就是
		 * 它，预留目标必须同格（KI-200 的硬约束），绝不能用"近端"覆盖。 */
		const TileIndex r3r_snap_tile = Yapf().R3RStaticTargetTile();
		if (pNode != nullptr && r3r_snap_tile != INVALID_TILE) {
			const VehicleID r3r_snap_veh = Yapf().R3RStaticTargetVehicle();
			for (Train *tr : VehiclesOnTile<VehicleType::Train>(pNode->GetLastTile())) {
				if (tr->First()->index == r3r_snap_veh) { best_on_consist = true; break; }
			}
			const TileIndex r3r_snap_far = Yapf().R3RStaticTargetFarTile();
			/* R3R（第 503 轮, S5, KI-676）：会合点优先。
			 *
			 * 会合点 = 车底近端「预留所在格」按轨型再往外一格（现场 1439,1874），
			 * 由快照 O(1) 算出。它一旦成立，"终点在哪"就没有第二种可能，下面那套
			 * "best 落在车底上取 best 格 / 否则按曼哈顿选近端"的端选逻辑整块跳过 ——
			 * 那套逻辑正是 20/23 条现场停在远端 1424（穿过整条车底、越站台后被
			 * 道岔轨型带进 1873）的来源。
			 *
			 * best_on_consist 只作诊断保留：终点收到会合点后，YAPF 不会停在车底
			 * 占着的格上，所以正常应为 0。 */
			const TileIndex r3r_meet = Yapf().R3RStaticMeetTile();
			if (r3r_meet != INVALID_TILE) {
				consist_head_tile = r3r_meet;
			} else if (best_on_consist) {
				consist_head_tile = pNode->GetLastTile();
			} else if (r3r_snap_far != INVALID_TILE &&
					DistanceManhattan(v->tile, r3r_snap_far) < DistanceManhattan(v->tile, r3r_snap_tile)) {
				consist_head_tile = r3r_snap_far;
			} else {
				consist_head_tile = r3r_snap_tile;
			}
		} else if (pNode != nullptr && IsRailStationTile(pNode->GetLastTile())) {
			/* R3R (第 276 轮续, KI-432): 绝不能把"自己"认成等待车底。
			 * 放行之后 TryReservePath() 把路径铺到 best 节点，那一格的预留记在
			 * 本车名下；下一 tick 在这里解析"谁等在这格"时 GetTrainForReservation()
			 * 先命中自己 ⇒ ct = 本车 ⇒ h = 本车链头（自己脚下） ⇒ consist_head_tile
			 * 等于起点 ⇒ reach() 首条即真 ⇒ best_td = 0，预留退化成 1 格、随即被
			 * CLEAR-STN 释放，挂接永远不成立（现场 CPL-HEAD head=254,233 与
			 * CPL-ENTRY tile=254,233 同格）。
			 * GetCouplePosition() 早有 other_vehicle->First()->index == v->index 的
			 * 同一守卫，这里补齐：命中自己就丢弃，回落到"格上真正停着的别的链"；
			 * 若该格上没有别的链，consist_head_tile 保持 INVALID_TILE，下游会退到
			 * pNode->GetLastTile()，绝不用自己脚下当耦合端。 */
			const VehicleID self_first = v->First()->index;
			Train *ct = GetTrainForReservation(pNode->GetLastTile(), TrackdirToTrack(pNode->GetLastTrackdir()));
			if (ct != nullptr && ct->First()->index == self_first) ct = nullptr;
			if (ct == nullptr) {
				for (Train *tr : VehiclesOnTile<VehicleType::Train>(pNode->GetLastTile())) {
					if (tr->IsFrontEngine() && tr->First()->index != self_first) { ct = tr; break; }
				}
			}
			if (ct != nullptr) {
				Train *h = ct->First();
				Train *t = ct->Last();
				if (h != nullptr && t != nullptr) {
					for (Train *tr : VehiclesOnTile<VehicleType::Train>(pNode->GetLastTile())) {
						if (tr->First() == h) { best_on_consist = true; break; }
					}
				}
				if (h != nullptr && t != nullptr) {
					/* R3R (KI-200): path end and reservation target must be the SAME end.
					 * YAPF accepted the search on a real consist tile (the log line
					 * "PFD-ACCEPT ... tile=58,19" shows the accepted tile carries the
					 * consist's head car) -- that tile is the end the loco can actually
					 * reach. Overriding it with the Manhattan-nearest end (58,23) made the
					 * path end at 58,19 while the reservation target was 58,23, so the
					 * hand-rolled reserve walk below had to trace a route back through the
					 * consist, reserving the whole detour (log: "CPL-BEST 58,19" then
					 * "CPL-HEAD best=58,19 head=58,23" then a 15-tile RP chain). Only when
					 * YAPF stopped on an EMPTY platform tile (the probe scans the rest of
					 * the platform for the consist) does the nearest end have to be
					 * resolved here. */
					if (best_on_consist) {
						consist_head_tile = pNode->GetLastTile();
					} else if (DistanceManhattan(v->tile, t->tile) < DistanceManhattan(v->tile, h->tile)) {
						consist_head_tile = t->tile;
					} else {
						consist_head_tile = h->tile;
					}
				} else if (h != nullptr) {
					consist_head_tile = h->tile;
				}
			}
		}
		if (pNode->parent == nullptr) {
			/* R3R: zero-length couple path - the best node is the origin itself
			 * (the locomotive already shares a tile with the waiting consist's
			 * coupling end). There is no path segment to walk back or reserve;
			 * report no track so ChooseTrainTrack parks the locomotive and the
			 * collision/couple handlers perform the physical join. Without this
			 * guard pPrev stays nullptr and the walk-back below dereferences it. */
			return INVALID_TRACKDIR;
		}
		/* R3R: reserve up to the consist's head car (the coupling point) instead of
		 * the far end of the platform - reserving the far end routes the loco through
		 * the consist and extends the reservation past the platform. */
		const TileIndex res_target_tile = (consist_head_tile != INVALID_TILE) ? consist_head_tile : pNode->GetLastTile();
		this->SetReservationTarget(pNode, res_target_tile, pNode->GetLastTrackdir());

		/* Walk through the path back to the origin. */
		Trackdir next_trackdir = INVALID_TRACKDIR;
		Node *pPrev = nullptr;
		TileIndex rp_last_tile = INVALID_TILE;
		/* R3R (修法第三档 S2): 摸路两遍法所需的状态。
		 *
		 * 病根：单段分支最后用 SetReservationTarget(pNode, rp_last_tile, ...)
		 * 把预留目标挂到了**根节点**（= 起点格）上，而 TryReservePath 的循环门槛是
		 * node->parent != nullptr ⇒ 循环零次、返回 true ⇒ "空手报成功"。
		 * 现场证据（build\R3R_debug.log:1631）：
		 *   CPLRES veh=57 origin=16,14 destTile=13,15 node=16,14 root=1 nTry=0 empty=1
		 *
		 * 治法是让"路径"和"目标"同源：rp() 摸路时只记录走过的格（第一遍，只读），
		 * 摸完之后按这份序列逐格预订（第二遍），不再依赖节点链 —— 节点链的 segment
		 * 是跨站台合并的，按它订会把车底整段一起订进去。
		 * 这也顺带避开 KI-504 的陷阱：边摸边订会被自己刚订的轨挡住，现在订的动作
		 * 全部挪到摸完之后。 */
		using R3RCoupleStep = std::pair<TileIndex, Trackdir>;
		std::vector<R3RCoupleStep> r3r_resv_path;
		bool r3r_single_seg = false;   ///< 走的是单段分支（rp() 摸路的那一支）
		uint r3r_hops = 0;
		/* R3R（第 528 轮, M1, 玩家 2026-11-29 拍板）：回溯只做一件事 —— 找到路径的
		 * 起点节点，交给下面铺预留。
		 *
		 * 原来这里逐节点调 CheckSafePositionOnNodeTo()（= FindSafeCouplePositionProc：
		 * 逐格 TryReserveRailTrack 试订再撤销）判"这一格能不能过"，失败就截断整条路
		 * （KI-690 的"截断到最后一格已验证位"、KI-691 的"只判到会合点为止"都是给它
		 * 打的补丁，状态量 r3r_truncated / r3r_trunc_tile / r3r_drive_end /
		 * r3r_goal_node 一并删除）。
		 *
		 * 那是把原生成本模型里的**软成本**硬化成**硬否决**：
		 *   yapf_costrail.hpp 的 ReservationCost() 对别人预留的站台/交叉轨只加
		 *   rail_pbs_station_penalty / rail_pbs_cross_penalty（"这条路贵一点"），
		 *   而回溯层直接判"这条路不存在"。同一问题两个答案 ⇒ A* 说可走、回溯说不可，
		 * 现场表现就是"预留成功却走错岔道 / 自锁 / 一格都订不出"（KI-510 / KI-358 /
		 * KI-516 / KI-690 / KI-691 全族）。
		 *
		 * 可达性本来就归 follower（follow_track.hpp 的 CanEnterNewTile 完全不查预留）
		 * 与真正订位的 TryReserveRailTrack。所以回溯不再预判 —— 与普通寻路一致。
		 * 预留的停止边界改由下面 R3RReservePathSequence() 的真实订位结果决定
		 * （第一个订不上的格即停、保留已订格），与原生 PBS 的粒度同构。 */
		while (pNode->parent != nullptr) {
			pPrev = pNode;
			pNode = pNode->parent;
			++r3r_hops;
		}

		next_trackdir = pPrev->GetTrackdir();
	if (pNode->parent == nullptr && pPrev != nullptr) {
		/* R3R: single-segment couple path. The target node's GetTrackdir() is
		 * the consist platform direction (points away from the loco), so the
		 * departure trackdir would send the loco the wrong way. Trace the rail
		 * network from the start tile to the consist to get the true departure
		 * direction. The walk is read-only since KI-504 / E1b: it no longer books
		 * any track of the path (booking from inside the pathfinder made the loco
		 * mask its own continuation on the next tick - see the note inside rp()). */
		TrackFollower ft(v, Yapf().GetCompatibleRailTypes());
		TileIndex st = pNode->GetLastTile();
		TileIndex tg = (consist_head_tile != INVALID_TILE) ? consist_head_tile : pPrev->GetLastTile();
		Trackdir best_td = INVALID_TRACKDIR;
		/* R3R (第 332 轮): best_td 属于哪一格。贪婪扫描取 st（机车自身格），
		 * 采纳 YAPF 首步时取首步格 —— 后者才是 new_tile。 */
		TileIndex best_start = st;
		std::function<bool(TileIndex, Trackdir, int)> reach = [&](TileIndex cur, Trackdir cur_td, int depth) -> bool {
			
			if (depth > 512) return false;
			if (cur == tg) return true;
			/* R3R: never route the couple loco through a depot - but allow the
			 * start tile, which may itself be the depot the loco is leaving
			 * (cur == st only occurs at the first call, at depth 0). */
			if (IsRailDepotTile(cur) && cur != st) return false;
			/* R3R (第 333 轮): 递进前自证 (cur, cur_td) 属于同一格 ——
			 * follow_track.hpp:140 的 dbg_assert_tile 对跨格的一对会直接断言崩溃，
			 * 任何调用方（含将来的）都不该把这种对子喂进来。 */
			if (cur_td == INVALID_TRACKDIR ||
					!HasBit(GetTileTrackdirBits(cur, ::TransportType::Rail, 0), cur_td)) {
				return false;
			}
			TrackFollower f2(v, Yapf().GetCompatibleRailTypes());
			if (!f2.Follow(cur, cur_td)) return false;
			/* R3R: TrackFollower leaps a whole platform in one step, so the
			 * consist head (tg) lying on that platform stretch would be skipped.
			 * Reconstruct the exact stretch the follower jumped over (its exit
			 * direction plus tiles_skipped) and treat tg as reached when it lies
			 * on it. Do NOT scan along the platform axis in both directions: any
			 * tile merely sharing the axis line (e.g. the consist standing at a
			 * neighbouring station on the same row) was mistaken for the target,
			 * which handed the walk-back a bogus departure direction pointing
			 * away from the consist. */
			if (f2.is_station && R3RSkippedStationStretchContains(cur, f2.new_tile, f2.exitdir, f2.tiles_skipped, tg)) return true;
			TrackdirBits tdb2 = f2.new_td_bits;
			if (tdb2 == TRACKDIR_BIT_NONE) return false;
			if (KillFirstBit(tdb2) == TRACKDIR_BIT_NONE) {
				return reach(f2.new_tile, FindFirstTrackdir(tdb2), depth + 1);
			}
			for (TrackdirBits tb = tdb2; tb != TRACKDIR_BIT_NONE; tb = KillFirstBit(tb)) {
				if (reach(f2.new_tile, (Trackdir)FindFirstBit(tb), depth + 1)) return true;
			}
			return false;
		};
		TrackdirBits tdb;
		tdb = GetTileTrackdirBits(st, ::TransportType::Rail, 0);

		/* R3R (第 332/333 轮, KI-446 续): ChooseTrainTrack 要的是 new_tile 上的轨，
		 * 也就是 YAPF 路径的**首步**。取首步必须按格配对 —— yapf_node_rail.hpp 的
		 * 两套访问器属于两个不同的格：
		 *   GetTile()     / GetTrackdir()      —— 节点自己那一格（key，同格，见 :85/:88）
		 *   GetLastTile() / GetLastTrackdir()  —— 本节点 segment 被截断的那一格（:157/:163）
		 * 第 332 轮把 GetLastTile() 与 GetTrackdir() 拼在一起，segment 跨多格时等于
		 * 拿 A 格的 trackdir 去 Follow B 格 ⇒ follow_track.hpp:140 的 dbg_assert_tile
		 * 直接崩（玩家 2026-10-27 报的崩溃）；本轮改成 GetTile()，并在交给
		 * TrackFollower 之前自证该格确有这根轨。
		 *
		 * 现场（build\R3R_debug.log）：CPL-BACK pPrev=15,15 td=2 parent=16,14 ptd=0
		 * —— 15,15/td=2 是 pPrev 的 segment **末端**那一对，不是它的 key；而贪婪扫描
		 * 的起点 st=16,14 只有 X（CPL-ORIGIN-TD tdb=0x101 tbits=0x1），能选到的只有
		 * td=0/8 ⇒ TrackdirToTrack=TRACK_X，交回 ChooseTrainTrack 后列车在岔口恒走直行。
		 *
		 * 所以：只要 pPrev 不是目标节点本身（r3r_hops > 1），直接采纳 YAPF 的首步，
		 * 并让 rp() 从首步格起走；只有单跳路径（pPrev 就是目标节点）时，它的
		 * trackdir 是车底的站台方向（背向机车，见下面 R3R 注释），才回落到原来的
		 * 贪婪扫描。校验 reach(first_tile, ...) 失败（例如首步格是车库、被 reach 的
		 * 车库守卫拒掉）时同样回落，保证该分支与改动前逐字一致。 */
		const TileIndex first_tile = pPrev->GetTile();
		const Trackdir yapf_first_td = pPrev->GetTrackdir();
		const TrackdirBits first_tdb = GetTileTrackdirBits(first_tile, ::TransportType::Rail, 0);
		const bool first_td_on_tile = (yapf_first_td != INVALID_TRACKDIR) && HasBit(first_tdb, yapf_first_td);
		const bool yapf_first_ok = (r3r_hops > 1) && first_td_on_tile &&
				(first_tile != st) && reach(first_tile, yapf_first_td, 0);
		if (yapf_first_ok) {
			best_td = yapf_first_td;
			best_start = first_tile;
		} else {
			for (; tdb != TRACKDIR_BIT_NONE; tdb = KillFirstBit(tdb)) {
				Trackdir td = (Trackdir)FindFirstBit(tdb);
				if (reach(st, td, 0)) { best_td = td; break; }
			}
		}
		if (best_td != INVALID_TRACKDIR) {
			next_trackdir = best_td;
			if (!dont_reserve) {
				std::function<bool(TileIndex, Trackdir, int)> rp;
				/* rp_impl = 原来的 rp() 本体；递归调用一律走 rp（带标记回滚的外壳）。 */
				std::function<bool(TileIndex, Trackdir, int)> rp_impl = [&](TileIndex cur, Trackdir cur_td, int depth) -> bool {
					
					/* R3R (KI-504, E1b): rp() is read-only - it deliberately books NOTHING.
					 * Booking from inside the pathfinder turns the loco's own reservation
					 * into its next obstacle: TrackFollower::CanEnterNewTile() removes every
					 * already-reserved track from the enterable set and does not exempt the
					 * booking train itself (follow_track.hpp), so the correct continuation
					 * gets masked and only the wrong branch stays enterable. Live case:
					 * 15,14 had TRACK_X booked, so the loco could no longer go straight on
					 * into 15,15 and was pushed onto the other branch. rp() now only walks
					 * the path to find rp_last_tile; the consist's whole-tile reservation
					 * plus the loco's normal PBS reservation protect the route. E2 replaces
					 * this with ExtendTrainReservation, E4 deletes rp() altogether. */
					if (depth > 512) return false;
					if (cur == tg) {
						/* R3R (KI-684, 第 517 轮, 2026-11-26, E-1): returning here meant the meeting
						 * tile itself never entered r3r_resv_path, so a plain-rail tg was never
						 * booked -- only the station-jump branch below ever pushed tg (KI-569).
						 * Live case: tg = 1439,1874 is a plain PBS signal tile, so 1439 was never
						 * reserved: the loco could not enter the last tile and the couple never
						 * fired (CPL-RES-OK ended at 1440,1874, RESV-SELF-AIR 1439,1874 had zero
						 * lines, only one COUPLE-OK in the whole session).
						 * Book tg like every other tile the loco has to drive into. Station and
						 * depot tiles keep the old rule -- the reservation stops at the platform
						 * and the station branch below books the whole platform in one step.
						 * Safety: if the bit is already ours, TryReserveRailTrack() answers
						 * RESV-SELF-AIR and counts it as a success (pbs.cpp R3RReservationHeldBySelf);
						 * if it is someone else's, the booking fails and leaves CPL-SAFE-FAIL on this
						 * very tile -- which is the diagnostic we want instead of a silent gap. */
						if ((cur != st || depth != 0) && !IsRailStationTile(cur) && !IsRailDepotTile(cur)) {
							r3r_resv_path.push_back(R3RCoupleStep{cur, cur_td});
						}
						return true;
					}
					if (!IsRailStationTile(cur) && !IsRailDepotTile(cur)) {
						/* 只记录物理走过、且需要预订的格：站台/车库不订（与 rp_last_tile
						 * 的口径一致——预留止于会合点，不越过车底）；起点格也不订
						 * （TryReservePath 的节点链同样跳过根节点）。
						 * 唯一例外是下面站台跳格分支补压的 tg 自己（KI-569）。 */
						if (cur != st || depth != 0) r3r_resv_path.push_back(R3RCoupleStep{cur, cur_td});
					}
					/* R3R: do not walk the path through a depot - but allow the start tile,
					 * which may itself be the depot the loco is leaving (cur == st
					 * only occurs at the first call, at depth 0). */
					if (IsRailDepotTile(cur) && cur != st) return false;
					/* R3R (第 333 轮): 同 reach()，Follow 之前自证 (cur, cur_td) 同格。 */
					if (cur_td == INVALID_TRACKDIR ||
							!HasBit(GetTileTrackdirBits(cur, ::TransportType::Rail, 0), cur_td)) {
						return false;
					}
					TrackFollower f3(v, Yapf().GetCompatibleRailTypes());
					if (!f3.Follow(cur, cur_td)) return false;
					if (f3.is_station && f3.tiles_skipped > 0 && R3RSkippedStationStretchContains(cur, f3.new_tile, f3.exitdir, f3.tiles_skipped, tg)) {
						/* R3R (第 400 轮, KI-569): 上面把站台格排除在清单之外，而这条跳格分支
						 * 一旦命中就直接宣布"路线经过 tg"。只认路不铺路 ⇒ 第二遍
						 * R3RReservePathSequence() 无格可订 ⇒ 站台段整段无人预订 ⇒ 机车开到
						 * 站台前一格就无已订格可进，停车后每 tick 从原地重算 ⇒ 自锁
						 * （现场：停在 248,127，248,130~248,133 全空，path=2 booked=2）。
						 * 这里补压 tg 自己一格：ReserveSingleTrack() 对站台格走整段平台预订
						 * （ReserveRailStationPlatform() 从 tg 沿回退方向逐格置位到平台头），
						 * 一格即覆盖整段；若改成逐格压，第二格会撞上自己刚订的位而失败。 */
						if (cur != tg) r3r_resv_path.push_back(R3RCoupleStep{tg, cur_td});
						return true;
					}
					TrackdirBits tdb3 = f3.new_td_bits;
					if (tdb3 == TRACKDIR_BIT_NONE) return false;
					if (KillFirstBit(tdb3) == TRACKDIR_BIT_NONE) {
						const Trackdir nd = FindFirstTrackdir(tdb3);
						if (rp(f3.new_tile, nd, depth + 1)) {
							return true;
						}
						return false;
					}
					for (TrackdirBits tb = tdb3; tb != TRACKDIR_BIT_NONE; tb = KillFirstBit(tb)) {
						const Trackdir nd = (Trackdir)FindFirstBit(tb);
						if (rp(f3.new_tile, nd, depth + 1)) {
							return true;
						}
					}
					return false;
				};
				/* R3R (第 332 轮): 从 best_td 真正所属的那一格开始走，否则
				 * Follow(first_tile 上的 trackdir) 会在 st 上直接失败，白走一趟。 */
				rp = [&](TileIndex cur, Trackdir cur_td, int depth) -> bool {
					/* 失败即回滚本次尝试记录下来的格，保证 r3r_resv_path 里只剩
					 * "最终成功的那条路线" —— 否则失败分支的格会被一起预订。 */
					const size_t r3r_mark = r3r_resv_path.size();
					if (!rp_impl(cur, cur_td, depth)) {
						r3r_resv_path.resize(r3r_mark);
						return false;
					}
					return true;
				};
				r3r_single_seg = true;
				rp(best_start, best_td, 0);
				if (rp_last_tile != INVALID_TILE) {
					this->SetReservationTarget(pNode, rp_last_tile, pNode->GetLastTrackdir());
				}
			}
		} else {
			/* R3R: no reachable departure direction (the only path went through the depot) - wait. */
			next_trackdir = INVALID_TRACKDIR;
		}
	}
		if (!dont_reserve) {
			bool reserved = false;
		size_t r3r_booked = 0;
		if (r3r_single_seg) {
			/* R3R (修法第三档 S2): 单段分支改走"两遍法" —— 目标与路径同源。
			 *
			 * 摸路（第一遍，只读）已经给出物理路线 r3r_resv_path，例如
			 *   15,14 → 15,15 → 14,15 → 13,15（止于会合点，不越过车底）。
			 * 这里按序逐格预订（第二遍）。按 KI-563 的原生粒度口径：订到第一个
			 * 失败格即停、保留已订格；只有一格都没订上时才如实返回失败，交
			 * train_cmd.cpp 的 KI-316 路径（FreeTrainTrackReservation +
			 * MarkTrainAsStuck）处置；绝不再出现 "reserved=1 而 nTry=0" 的空真。
			 */
			if (!r3r_resv_path.empty()) {
				const PBSTileInfo origin = PBSTileInfo(v->tile, v->GetVehicleTrackdir(), false);
				/* R3R (第 525 轮续, KI-692)：第一段预留必须铺到**机车脚下那一格**。
				 *
				 * 玩家 2026-11-27 原话：「veh15 的第一段预留应该到 1457,1874 截止，但它实际
				 * 到了 1456,1874 才截止」。现场（build\R3R_debug.log:3033）：
				 *   CPL-FIRST-TD st=1457,1874 … at=1456,1874 … start=1456,1874
				 *   CPL-RES-OK … tiles=1456,1874/0;1455,1874/0;…
				 * `st` 就是机车脚下格，而 `rp()` 从 YAPF 首步格（1456）起步 ——
				 * rp_impl() 里"跳过起点格"的写法是 `cur != st || depth != 0`，只有 `rp()`
				 * 从 `st` 起步时才生效；从首步格起步时 `st` 根本没被访问，跳过变成整格丢失。
				 *
				 * 补法：把 `{origin.tile, origin.trackdir}`（机车自身格 + 自身轨向）先尽力订
				 * 一次，订上了才插到清单头。订不上（例如该格交叉轨被别人占）就不插，绝不
				 * 让整条序列在第一步失败。插进来之后第二遍会以 RESV-SELF-AIR 通过，不影响
				 * booked 的语义（它本来就是自己压着的格）。 */
				if (r3r_resv_path.front().first != origin.tile &&
						origin.trackdir != INVALID_TRACKDIR &&
						!IsRailStationTile(origin.tile) && !IsRailDepotTile(origin.tile) &&
						TryReserveRailTrackdir(v, origin.tile, origin.trackdir)) {
					r3r_resv_path.insert(r3r_resv_path.begin(), R3RCoupleStep{origin.tile, origin.trackdir});
				}
				/* R3R（第 528 轮, M1）：KI-691 的"被截断的路径必须收在安全位上"整块删除。
				 *
				 * 它存在的唯一前提是"回溯层会判某格不能过、于是把路截短"（KI-690）。
				 * 那段预判已删（见上面回溯循环的说明），路径不再被截断，也就没有
				 * "不安全的截止位"需要收口：预留的真实边界 = 第一个订不上的格，
				 * 由 R3RReservePathSequence() 如实回答，与原生 PBS 同构。
				 * 玩家 2026-11-27 报的 (1442,1874) 那种"停在岔口前一格"的成因是
				 * 截断本身，不是缺少这一道收口。 */
			}
			/* R3R（第 531 轮, 修法 C, 玩家 2026-11-30 拍板「同意使用修法C」）：
			 * 预留边界 = **min(安全位, 目的地)**。
			 *
			 * 病根（玩家现场观察 + build\R3R_debug.log 2026-11-30 02:21:47 佐证）：
			 *   CPL-RESV-END veh=66 front=1513,1877 resvEnd=1513→1424 一带
			 * 机车一次把整条 ~90 格铺到车底自己那一格，**跨过沿途所有 PBS 信号**，
			 * 与原生"铺到下一个安全位 → 开过去 → 再续铺"完全不同。差别在代码：
			 * 原生 CYapfFollowRailT 在 SetReservationTarget() 之后还会调
			 * FindSafePositionOnSafePositionNodes() 把目标改写到第一个安全位；
			 * 挂接分支没调，目标停在目的地节点 ⇒ TryReservePath 走完全程。
			 *
			 * 修法 C：沿**行驶方向**找第一个 IsSafeWaitingPosition() 为真的格，
			 * 找到就把路径截到它（含）；一个都没有才保留整条（直达会合点）。
			 * 于是中段与原生 PBS 同构（逐段推进），而最后一段仍能冲进
			 * "按定义不安全"的站台格 —— 正是玩家第 528 轮口径
			 * 「除了目的地不安全之外，其它跟普通寻路一模一样」的字面实现。
			 *
			 * 尺子与原生同一把：include_line_end = true（与 pbs.cpp 里
			 * ftoti.res.okay 的调用一致），90 度转弯口径取 TrackFollower 的设置。 */
			if (r3r_resv_path.size() > 1) {
				for (size_t i = 0; i + 1 < r3r_resv_path.size(); i++) {
					if (IsSafeWaitingPosition(v, r3r_resv_path[i].first, r3r_resv_path[i].second,
							true, !TrackFollower::Allow90degTurns())) {
						r3r_resv_path.resize(i + 1);
						break;
					}
				}
			}
			if (!r3r_resv_path.empty()) {
				const R3RCoupleStep &r3r_last = r3r_resv_path.back();
				this->SetReservationTarget(pNode, r3r_last.first, r3r_last.second);
				reserved = this->R3RReservePathSequence(r3r_resv_path, r3r_booked);
				/* R3R（第 528 轮, M1）：一格都订不上 ⇒ 路线被别人的预留/信号挡住。
				 * 告诉上层"这是被挡、不是没目标"，让它原地等而不是降级普通寻路
				 * （降级正是"走错股道"的来源；玩家 2026-10-28 原话：「它自己的路径被
				 * 挡住了那就等待啊，等到路径被放出来啊」）。 */
				if (!reserved) _r3r_couple_path_blocked = true;
				/* KI-563：部分预留时把预留终点收到"最后一格已订"，否则后续逻辑
				 * 以为整条到会合点都在自己名下。原生 PBS 的预留终点本来就是
				 * 逐段推进的。 */
				if (reserved && r3r_booked > 0 && r3r_booked < r3r_resv_path.size()) {
					const R3RCoupleStep &r3r_stop = r3r_resv_path[r3r_booked - 1];
					this->SetReservationTarget(pNode, r3r_stop.first, r3r_stop.second);
				}
			}
			/* 摸路一格都没给出 ⇒ 没有可订的东西，直接报失败（不许空手成功）。 */
		} else {
			/* R3R (第 503 轮): 挂接摸路也走"全有或全无"。原来这里传 unsafe_pos=true，
			 * 即"不查终点、格级失败不回滚、答案本不参与"；现在终点交给
			 * pbs.cpp 的 partner-air 豁免放行（check_target_free=true），格级失败
			 * 整段回滚（atomic=true），答案本仍不参与（record_answer=false）。 */
			/* R3R（第 531 轮, 修法 C）：节点链分支同样把预留边界收到
			 * min(安全位, 目的地) —— 从起点侧（父链末端）往目标方向扫，
			 * 第一个"整节点所有格都是安全位"的节点即停止边界。 */
			Node *r3r_stop_node = nullptr;
			{
				std::vector<Node *> r3r_nodes;
				for (Node *n = pNode; n != nullptr && n->parent != nullptr; n = n->parent) r3r_nodes.push_back(n);
				for (auto it = r3r_nodes.rbegin(); it != r3r_nodes.rend(); ++it) {
					Node *const n = *it;
					bool r3r_all_safe = true;
					n->template IterateTiles<CYapfReserveTrack<Types>>(v, Yapf(), [&](TileIndex t, Trackdir td) -> bool {
						if (!IsSafeWaitingPosition(v, t, td, true, !TrackFollower::Allow90degTurns())) {
							r3r_all_safe = false;
							return false;
						}
						return true;
					});
					if (r3r_all_safe) {
						r3r_stop_node = n;
					} else {
						break;
					}
				}
				if (r3r_stop_node != nullptr && r3r_stop_node != pNode) {
					this->SetReservationTarget(r3r_stop_node, r3r_stop_node->GetLastTile(), r3r_stop_node->GetLastTrackdir());
					pNode = r3r_stop_node;
					next_trackdir = pNode->GetTrackdir();
				}
			}
			reserved = this->TryReservePath(nullptr, pNode->GetLastTile(),
					/*atomic*/ true, /*check_target_free*/ true, /*record_answer*/ false);
		}
			return reserved ? next_trackdir : INVALID_TRACKDIR;
		}

		return next_trackdir;
	}
};

template <class Types>
class CYapfFollowAnySafeTileRailT : public CYapfReserveTrack<Types> {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type
	typedef typename Node::Key Key; ///< key to hash tables

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfBaseT::PfFollowNodeFunc */
	inline void PfFollowNode(Node &old_node)
	{
		TrackFollower follower{Yapf().GetVehicle(), Yapf().GetCompatibleRailTypes()};
		if (follower.Follow(old_node.GetLastTile(), old_node.GetLastTrackdir()) && follower.MaskReservedTracks()) {
			Yapf().AddMultipleNodes(&old_node, follower);
		}
	}

	/** @copydoc CYapfBaseT::TransportTypeCharFunc */
	inline char TransportTypeChar() const
	{
		return 't';
	}

	static bool stFindNearestSafeTile(const Train *v, TileIndex t1, Trackdir td, bool override_railtype)
	{
		/* Create pathfinder instance */
		Tpf pf1;
		bool result1;
		if (GetDebugLevel(DebugLevelID::yapfdesync) < 1 && GetDebugLevel(DebugLevelID::desync) < 2) {
			result1 = pf1.FindNearestSafeTile(v, t1, td, override_railtype, false);
		} else {
			bool found_path_1, found_path_2;
			pf1.FindNearestSafeTile(v, t1, td, override_railtype, true, &found_path_1);
			Tpf pf2;
			pf2.DisableCache(true);
			result1 = pf2.FindNearestSafeTile(v, t1, td, override_railtype, false, &found_path_2);
			if (found_path_1 != found_path_2) {
				Debug(desync, 0, "CACHE ERROR: FindSafeTile() = [{}, {}]", found_path_1 ? "T" : "F", found_path_2 ? "T" : "F");
				DumpState(pf1, pf2);
			} else if (found_path_2) {
				CYapfFollowAnySafeTileRailT::stDesyncCheck(pf1, pf2, "CACHE ERROR: FindSafeTile()", true);
			}
		}

		return result1;
	}

	bool FindNearestSafeTile(const Train *v, TileIndex t1, Trackdir td, bool override_railtype, bool dont_reserve, bool *found_path = nullptr)
	{
		/* Set origin and destination. */
		Yapf().SetOrigin(t1, td);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(true);
		Yapf().SetDestination(v, override_railtype);

		bool bFound = Yapf().FindPath(v);
		if (found_path) *found_path = bFound;
		if (!bFound) return false;

		/* Found a destination, set as reservation target. */
		Node *node = Yapf().GetBestNode();
		this->SetReservationTarget(node, node->GetLastTile(), node->GetLastTrackdir());

		/* Walk through the path back to the origin. */
		auto &safe_position_nodes = CYapfReserveTrackSafePositionNodes<Node>::safe_position_nodes;
		safe_position_nodes.clear();
		Node *prev = nullptr;
		while (node->parent != nullptr) {
			prev = node;
			node = node->parent;

			safe_position_nodes.push_back(prev);
		}
		this->FindSafePositionOnSafePositionNodes();

		return dont_reserve || this->TryReservePath(nullptr, node->GetLastTile());
	}
};

template <class Types>
class CYapfFollowRailT : public CYapfReserveTrack<Types> {
public:
	typedef typename Types::Tpf Tpf; ///< the pathfinder class (derived from THIS class)
	typedef typename Types::TrackFollower TrackFollower;
	typedef typename Types::NodeList::Item Node; ///< this will be our node type
	typedef typename Node::Key Key; ///< key to hash tables

protected:
	/** @copydoc CYapfBaseT::Yapf */
	inline Tpf &Yapf()
	{
		return *static_cast<Tpf *>(this);
	}

public:
	/** @copydoc CYapfBaseT::PfFollowNodeFunc */
	inline void PfFollowNode(Node &old_node)
	{
		const Train *v = Yapf().GetVehicle();
		TrackFollower follower(v);
		if (old_node.flags_u.flags_s.reverse_pending && old_node.segment->end_segment_reason.Any({EndSegmentReason::SafeTile, EndSegmentReason::Depot, EndSegmentReason::DeadEnd})) {
			Node *rev_node = &old_node;
			uint length = 0;
			while (rev_node != nullptr && !rev_node->segment->end_segment_reason.Test(EndSegmentReason::Reverse)) {
				length += rev_node->GetNodeLength(v, Yapf(), *this);
				rev_node = rev_node->parent;
			}
			if (rev_node != nullptr && length >= v->gcache.cached_total_length) {
				if (follower.Follow(rev_node->GetLastTile(), ReverseTrackdir(rev_node->GetLastTrackdir()))) {
					Yapf().AddMultipleNodes(&old_node, follower, [&](Node &n) {
						n.flags_u.flags_s.reverse_pending = false;
						n.flags_u.flags_s.teleport = true;
					});
				}
				return;
			} else if (old_node.segment->end_segment_reason.Any({EndSegmentReason::Depot, EndSegmentReason::DeadEnd})) {
				return;
			}
		}
		if (follower.Follow(old_node.GetLastTile(), old_node.GetLastTrackdir())) {
			Yapf().AddMultipleNodes(&old_node, follower);
		}
	}

	/** @copydoc CYapfBaseT::TransportTypeCharFunc */
	inline char TransportTypeChar() const
	{
		return 't';
	}

	static Trackdir stChooseRailTrack(const Train *v, TileIndex tile, DiagDirection enterdir, TrackBits tracks, bool &path_found, bool reserve_track, PBSTileInfo *target, TileIndex *dest)
	{
		/* create pathfinder instance */
		Tpf pf1;
		Trackdir result1;

		if (GetDebugLevel(DebugLevelID::yapfdesync) < 1 && GetDebugLevel(DebugLevelID::desync) < 2) {
			result1 = pf1.ChooseRailTrack(v, tile, enterdir, tracks, path_found, reserve_track, target, dest);
		} else {
			result1 = pf1.ChooseRailTrack(v, tile, enterdir, tracks, path_found, false, nullptr, nullptr);
			Tpf pf2;
			pf2.DisableCache(true);
			Trackdir result2 = pf2.ChooseRailTrack(v, tile, enterdir, tracks, path_found, reserve_track, target, dest);
			if (result1 != result2) {
				Debug(desync, 0, "CACHE ERROR: ChooseRailTrack() = [{}, {}]", result1, result2);
				DumpState(pf1, pf2);
			} else if (result1 != INVALID_TRACKDIR) {
				CYapfFollowRailT::stDesyncCheck(pf1, pf2, "CACHE ERROR: ChooseRailTrack()", true);
			}
		}

		return result1;
	}

	inline Trackdir ChooseRailTrack(const Train *v, TileIndex, DiagDirection, TrackBits, bool &path_found, bool reserve_track, PBSTileInfo *target, TileIndex *dest)
	{
		if (target != nullptr) target->tile = INVALID_TILE;
		if (dest != nullptr) *dest = INVALID_TILE;

		/* set origin and destination nodes */
		PBSTileInfo origin;
		if (v->current_order.IsType(OT_GOTO_COUPLE) && !v->current_order.GetCoupleIsDepot()) {
			/* R3R: when coupling, start the path from the loco itself.
			 * FollowTrainReservation would walk the consist's platform reservation up
			 * to its far end, and the path would then extend past the platform.
			 * Depot-type coupling (GetCoupleIsDepot()) must NOT take this shortcut:
			 * it drives to a depot exactly like OT_GOTO_DEPOT, and pinning the origin
			 * to the vehicle's own tile (which is the depot tile when parked inside)
			 * makes the safe-position back-walk fail, so no reservation is ever made.
			 *
			 * R3R（第 533 轮, KI-719, R-533-A）：起点必须是**行进前端**，不是链头机车。
			 *
			 * 现场（玩家 2026-12-01）：「前往路点（尽头式，列车在此转换 movingfront）
			 * → 前往车站挂接」这个订单结构下，列车执行完路点命令之后**调头时总会**
			 * 出现预留紊乱。
			 *
			 * 根因：`v` 是链头（机车），而"行进前端"按 vehicle_base.h:543 是
			 *   GetMovingFront() = IsDrivingBackwards() ? Last() : First()
			 * 单端牵引的编组在尽头路点掉头后 DrivingBackwards 为真 ⇒ 行进前端变成
			 * Last()（原来的尾车），而 `v->tile` 仍在机车所在格 —— 此刻那是**车尾**。
			 * 于是 A* 从车尾出发、沿整个车身往车头方向算路，而调用方
			 * ChooseTrainTrack(consist, tile, enterdir, tracks) 问的是"行进前端下一格
			 * 该走哪条轨" ⇒ 两个坐标系错位 ⇒ 预留围着车身乱铺 = 玩家看到的预留紊乱。
			 *
			 * 为什么平时看不出来：不掉头时 mf == First() == v，两种写法逐字等价；
			 * 掉头是唯一会分叉的时机，所以症状表现为"调头时总是出现"。
			 *
			 * 原生对照：pbs.cpp:1435-1438 的 FollowTrainReservation() 起点用的正是
			 * GetMovingFront() 的 tile/trackdir。本条改成同一口径，等于把当初为
			 * "别顺着车底的站台预留走到站台远端"而加的偏移，修正成不影响方向语义的形式。
			 *
			 * 保留 v->tile 作为 mf 为空时的兜底（正常链不会为空，与 pbs.cpp 同构）。 */
			const Train *const r3r_moving_front = v->GetMovingFront();
			origin = (r3r_moving_front != nullptr)
					? PBSTileInfo(r3r_moving_front->tile, r3r_moving_front->GetVehicleTrackdir(), false)
					: PBSTileInfo(v->tile, v->GetVehicleTrackdir(), false);
		} else {
			origin = FollowTrainReservation(v, nullptr, FollowTrainReservationFlag::OkayUnused);
		}
		/* R3R (答案本): 先试照抄上一次的路径，铺成功即不进 YAPF。 */
		if (reserve_track) {
			Trackdir answer_td = INVALID_TRACKDIR;
			/* R3R（第 531 轮, R-531-B = C-2）：挂接订单**不读答案本**。
			 * 答案本的键是 v->dest_tile（订单车站），而挂接的目的地是会合点格；
			 * 照抄会拿到一条通向车站其它排的旧路径。判据用 R3RMeetTile() != INVALID_TILE
			 * （= 本实例的目的地是挂接目的地），普通寻路恒为 INVALID_TILE 故行为不变。 */
			/* R3R (第 573 轮, KI-804)：普通寻路已获授权复用答案本缓存。 */
			if (R3R_ANSWER_BOOK_ENABLED && Yapf().R3RMeetTile() == INVALID_TILE && this->R3RAnswerReplay(v, origin, target, dest, &answer_td)) {
				path_found = true;
				return answer_td;
			}
		}

		Yapf().SetOrigin(origin.tile, origin.trackdir, INVALID_TILE, INVALID_TRACKDIR, 1);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(true);
		Yapf().SetDestination(v);

		/* find the best path */
		path_found = Yapf().FindPath(v);

		/* if path not found - return INVALID_TRACKDIR */
		Trackdir next_trackdir = INVALID_TRACKDIR;
		Node *node = Yapf().GetBestNode();
		if (node != nullptr) {
			/* reserve till end of path */
			this->SetReservationTarget(node, node->GetLastTile(), node->GetLastTrackdir());

			/* path was found or at least suggested
			 * walk through the path back to the origin */
			auto &safe_position_nodes = CYapfReserveTrackSafePositionNodes<Node>::safe_position_nodes;
			safe_position_nodes.clear();
			Node *prev = nullptr;
			while (node->parent != nullptr) {
				prev = node;
				node = node->parent;

				safe_position_nodes.push_back(prev);
			}
			this->FindSafePositionOnSafePositionNodes();

			/* If the best PF node has no parent, then there is no (valid) best next trackdir to return.
			 * This occurs when the PF is called while the train is already at its destination. */
			if (prev == nullptr) return INVALID_TRACKDIR;

			/* return trackdir from the best origin node (one of start nodes) */
			Node &best_next_node = *prev;
			next_trackdir = best_next_node.GetTrackdir();

			if (reserve_track && path_found) {
				if (dest != nullptr) *dest = Yapf().GetBestNode()->GetLastTile();
				/* R3R（第 531 轮, R-531-B = C-2）：挂接**不写答案本**。
				 * record_answer 显式传 false 以免逐格序列在 _r3r_answer_build 里白攒一遍；
				 * commit 也跳过（答案本键是 dest_tile，与挂接目的地不匹配）。 */
				const bool r3r_is_couple = (Yapf().R3RMeetTile() != INVALID_TILE);
				if (this->TryReservePath(target, node->GetLastTile(), /*atomic*/ true, /*check_target_free*/ true, /*record_answer*/ !r3r_is_couple)) {
					/* R3R (答案本): 本次路径已逐格铺好，收进答案本供下一次照抄。 */
					/* R3R (第 557 轮, M3): L1 轨迹层在同一处提交，但**必须先于** L0 ——
					 * R3RAnswerCommit() 会把 `_r3r_answer_build` swap 走（联机时直接 clear），
					 * 之后就没有可复制的序列了。 */
					if (!r3r_is_couple) {
						R3RRoutePlanCommit(v->index, v->dest_tile);
						R3RAnswerCommit(v->index, v->dest_tile);
					}
				}
			}
		}

		/* Treat the path as found if stopped on the first two way signal(s). */
		path_found |= Yapf().stopped_on_first_two_way_signal;
		return next_trackdir;
	}

	static bool stCheckReverseTrain(const Train *v, TileIndex t1, Trackdir td1, TileIndex t2, Trackdir td2, int reverse_penalty, TraceRestrictProgramInputFlags tracerestrict_flags)
	{
		Tpf pf1;
		bool result1 = pf1.CheckReverseTrain(v, t1, td1, t2, td2, reverse_penalty, tracerestrict_flags);

		if (GetDebugLevel(DebugLevelID::yapfdesync) > 0 || GetDebugLevel(DebugLevelID::desync) >= 2) {
			Tpf pf2;
			pf2.DisableCache(true);
			bool result2 = pf2.CheckReverseTrain(v, t1, td1, t2, td2, reverse_penalty, tracerestrict_flags);
			if (result1 != result2) {
				Debug(desync, 2, "CACHE ERROR: CheckReverseTrain() = [{}, {}]", result1 ? "T" : "F", result2 ? "T" : "F");
				DumpState(pf1, pf2);
			} else if (result1) {
				CYapfFollowRailT::stDesyncCheck(pf1, pf2, "CACHE ERROR: CheckReverseTrain()", false);
			}
		}

		return result1;
	}

	inline bool CheckReverseTrain(const Train *v, TileIndex t1, Trackdir td1, TileIndex t2, Trackdir td2, int reverse_penalty, TraceRestrictProgramInputFlags tracerestrict_flags)
	{
		/* create pathfinder instance
		 * set origin and destination nodes */
		Yapf().SetOrigin(t1, td1, t2, td2, reverse_penalty);
		Yapf().SetTreatFirstRedTwoWaySignalAsEOL(false);
		Yapf().SetTraceRestrictProgramInputFlags(tracerestrict_flags);
		Yapf().SetDestination(v);

		/* find the best path */
		if (!Yapf().FindPath(v)) return false;

		/* path was found
		 * walk through the path back to the origin */
		Node *node = Yapf().GetBestNode();
		while (node->parent != nullptr) {
			node = node->parent;
		}

		/* check if it was reversed origin */
		bool reversed = (node->cost != 0);
		return reversed;
	}
};

template <class Tpf_, class Ttrack_follower, template <class Types> class TdestinationT, template <class Types> class TfollowT>
struct CYapfRail_TypesT {
	typedef CYapfRail_TypesT<Tpf_, Ttrack_follower, TdestinationT, TfollowT>  Types;

	typedef Tpf_                                Tpf;
	typedef Ttrack_follower                     TrackFollower;
	typedef CRailNodeList                       NodeList;
	typedef Train                               VehicleType;
	typedef CYapfBaseT<Types>                   PfBase;
	typedef TfollowT<Types>                     PfFollow;
	typedef CYapfOriginTileTwoWayT<Types>       PfOrigin;
	typedef TdestinationT<Types>                PfDestination;
	typedef CYapfSegmentCostCacheGlobalT<Types> PfCache;
	typedef CYapfCostRailT<Types>               PfCost;
};

template <typename Types>
struct CYapfRailBase : CYapfT<Types> {
	typedef typename Types::NodeList::Item Node;

	/**
	 * In some cases an intermediate node branch should be pruned.
	 * The most prominent case is when a red EOL signal is encountered, but
	 * there was a segment change (e.g. a rail type change) before that. If
	 * the branch would not be pruned, the rail type change location would
	 * remain the best intermediate node, and thus the vehicle would still
	 * go towards the red EOL signal.
	 * @param n The node to start pruning at.
	 */
	void PruneIntermediateNodeBranch(Node *n)
	{
		bool intermediate_on_branch = false;
		while (n != nullptr && !n->segment->end_segment_reason.Test(EndSegmentReason::ChoiceFollows)) {
			if (n == this->best_intermediate_node) intermediate_on_branch = true;
			n = n->parent;
		}
		if (intermediate_on_branch) this->best_intermediate_node = n;
	}
};

struct CYapfRail         : CYapfRailBase<CYapfRail_TypesT<CYapfRail        , CFollowTrackRail    , CYapfDestinationTileOrStationRailT, CYapfFollowRailT>> {};
struct CYapfRailNo90     : CYapfRailBase<CYapfRail_TypesT<CYapfRailNo90    , CFollowTrackRailNo90, CYapfDestinationTileOrStationRailT, CYapfFollowRailT>> {};

struct CYapfAnyDepotRail     : CYapfRailBase<CYapfRail_TypesT<CYapfAnyDepotRail,     CFollowTrackRail    , CYapfDestinationAnyDepotRailT     , CYapfFollowAnyDepotRailT>> {};
struct CYapfAnyDepotRailNo90 : CYapfRailBase<CYapfRail_TypesT<CYapfAnyDepotRailNo90, CFollowTrackRailNo90, CYapfDestinationAnyDepotRailT     , CYapfFollowAnyDepotRailT>> {};

/* R3R（第 531 轮, R-531-A, 玩家 2026-11-30 拍板「我认可R-531-A，即选择"是"」）：
 * 挂接寻路不再自带一套 follower，改为与普通寻路共用原生 CYapfFollowRailT。
 *
 * 两套的唯一差异从此只剩 TdestinationT：
 *   CYapfRail       : CYapfDestinationTileOrStationRailT
 *   CYapfCoupleRail : CYapfDestinationTrainRailT      <- 目的地 = 会合点单格
 * ⇒ 起点（FollowTrainReservation）、段缓存、答案本钩子、回溯（FindSafePosition-
 *   OnSafePositionNodes）、预留（TryReservePath）、失败处置全部逐字共用。
 *
 * 分叉当初的三条理由（无 partner-air / 终点检查把对方预留当障碍 / 目的地要动态扫）
 * 已分别由第 345&368&503 轮、第 528 轮 P0 解决，一条都不剩。
 *
 * 修法 C（min(安全位, 目的地)）已下沉到共享的 FindSafePositionOnSafePositionNodes()，
 * 由 R3RMeetTile() 钩子驱动 —— 普通寻路恒返回 INVALID_TILE 故行为不变。
 *
 * CYapfFollowCoupleRailT 保留未删，便于回退（把 TfollowT 换回去即可）。 */
struct CYapfCoupleRail     : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRail,     CFollowTrackRail    , CYapfDestinationTrainRailT, CYapfFollowRailT>> {};
struct CYapfCoupleRailNo90 : CYapfRailBase<CYapfRail_TypesT<CYapfCoupleRailNo90, CFollowTrackRailNo90, CYapfDestinationTrainRailT, CYapfFollowRailT>> {};

struct CYapfAnySafeTileRail     : CYapfRailBase<CYapfRail_TypesT<CYapfAnySafeTileRail    , CFollowTrackFreeRail    , CYapfDestinationAnySafeTileRailT , CYapfFollowAnySafeTileRailT>> {};
struct CYapfAnySafeTileRailNo90 : CYapfRailBase<CYapfRail_TypesT<CYapfAnySafeTileRailNo90, CFollowTrackFreeRailNo90, CYapfDestinationAnySafeTileRailT , CYapfFollowAnySafeTileRailT>> {};


Track YapfTrainChooseTrack(const Train *v, TileIndex tile, DiagDirection enterdir, TrackBits tracks, bool &path_found, bool reserve_track, PBSTileInfo *target, TileIndex *dest)
{
	Trackdir td_ret = _settings_game.pf.forbid_90_deg
		? CYapfRailNo90::stChooseRailTrack(v, tile, enterdir, tracks, path_found, reserve_track, target, dest)
		: CYapfRail::stChooseRailTrack(v, tile, enterdir, tracks, path_found, reserve_track, target, dest);

	return (td_ret != INVALID_TRACKDIR) ? TrackdirToTrack(td_ret) : FindFirstTrack(tracks);
}

static bool YapfTrainCheckReverse(const Train *v, TileIndex tile, Trackdir td, TileIndex tile_rev, Trackdir td_rev, int reverse_penalty)
{
	TraceRestrictProgramInputFlags input_flags{};
	bool swapped = false;
	if (reverse_penalty < 0) {
		reverse_penalty = -reverse_penalty;
		swapped = true;
		input_flags.Set(TraceRestrictProgramInputFlag::InvertDrivingDirection);

		std::swap(tile, tile_rev);
		std::swap(td, td_rev);
	} else if (reverse_penalty == 0) {
		/* slightly hackish: If the pathfinders finds a path, the cost of the first node is tested to distinguish between forward- and reverse-path. */
		reverse_penalty = 1;
	}

	bool reverse = _settings_game.pf.forbid_90_deg
		? CYapfRailNo90::stCheckReverseTrain(v, tile, td, tile_rev, td_rev, reverse_penalty, input_flags)
		: CYapfRail::stCheckReverseTrain(v, tile, td, tile_rev, td_rev, reverse_penalty, input_flags);

	return reverse != swapped;
}

constexpr int DRIVING_BACKWARDS_PENALTY = 100 * YAPF_TILE_LENGTH;

bool YapfTrainCheckReverse(const Train *v)
{
	const Train *moving_front = v->GetMovingFront();
	const Train *moving_back = v->GetMovingBack();

	/* get trackdirs of both ends */
	Trackdir td = moving_front->GetVehicleTrackdir();
	Trackdir td_back = moving_back->GetVehicleTrackdir();

	/* R3R (KI-107): GetVehicleTrackdir() can legitimately return INVALID_TRACKDIR
	 * without asserting internally in two cases: (a) the vehicle is flagged
	 * crashed, and (b) it sits in a tunnel/bridge (track == TRACK_BIT_WORMHOLE)
	 * whose across-tunnel/bridge track bits cannot be resolved (pre-existing
	 * upstream guard) or whose track does not match the bridge exit direction
	 * (TrackExitdirToTrackdir returns INVALID_TRACKDIR). Every other "no track
	 * bits" case used to assert inside TrackDirectionToTrackdir(), so it is not
	 * what the crash report shows. CheckReverseTrain() only guards the FRONT end
	 * (moving_front->track != TRACK_BIT_NONE) and the original code fed
	 * moving_back->GetVehicleTrackdir() straight into ReverseTrackdir(), which
	 * asserts on INVALID_TRACKDIR (track_func.h:249) and killed the game right
	 * after Couple(). Never suggest reversing unless both ends have a usable
	 * trackdir, and log the state so the true source can be pinned down. */
	if (unlikely(td == INVALID_TRACKDIR || td_back == INVALID_TRACKDIR ||
			moving_front->track == TRACK_BIT_NONE || moving_back->track == TRACK_BIT_NONE)) {
		return false;
	}

	Trackdir td_rev = ReverseTrackdir(td_back);

	/* tiles where front and back are */
	TileIndex tile = moving_front->tile;
	TileIndex tile_rev = moving_back->tile;

	/* R3R: after a nose-to-nose coupling the consist can sit spatially folded -
	 * its "back" vehicle is physically in FRONT of the locomotive (several
	 * vehicles share one tile). The reverse heuristic compares the forward path
	 * from the front origin with the backward path from the back origin; a
	 * folded chain misleads it into recommending a flip onto a heading that
	 * cannot reach the destination (REVERSEDIR then CRT found=0, train stranded).
	 * Detect the fold: the back wagon lies ahead of the front vehicle along the
	 * front vehicle's *travelling* direction -> never suggest reversing in that state.
	 *
	 * R3R (KI-242, 2026-09-28): the yardstick must be the direction the chain
	 * TRAVELS (GetMovingDirection(), i.e. reverse(direction) while
	 * DrivingBackwards), not the raw `direction`. With db=1 the chain order is
	 * inverted relative to `direction`, so the raw value reads a perfectly
	 * healthy backward-driving consist as folded and vetoes the very reversal
	 * that would extricate it.
	 *
	 * Live report (build/R3R_debug.log, "1917行附近"): loco 27 was decoupled out
	 * of a consist at station 60,2x and left as chain 27(60,21) -> 28(60,20) ->
	 * 29(60,20) with db=1 (so its moving front is its tail 29 at 60,20 and it
	 * travels NORTH), while its next order's destination was tile 60,31, i.e.
	 * SOUTH, and the released consist 0..5 stood parked on 60,20/60,19 to the
	 * north holding their own reservations. North was therefore blocked, and the
	 * only way out was to reverse (flip DrivingBackwards,
	 * train_flip_reverse_allowed = none) and leave through the south end - but
	 * this test vetoed it: "CRT-FOLD veh=27 tile=60,20 dir=3 backTile=60,21
	 * rel=0,1 dot=1" followed by ~100 lines of "TRP veh=27 ... spd=0 => ok=0
	 * res=0" (no path, no reservation, train frozen) until the unrelated
	 * "reverse at signals" stuck-timer finally turned it around.
	 *
	 * `direction` 3 (SE) = tile delta (0,+1); rel = tail 27 - head 29 = (0,+1),
	 * dot = +1 -> vetoed. Measured against the travelled direction 7 (NW) =
	 * (0,-1) the same pair is dot = -1, i.e. the tail is properly *behind* the
	 * front, which is what it is. Genuinely folded chains are reached with db=0
	 * (Couple() normalises the flag), so their verdict is unchanged; this only
	 * stops the false positive. Identical reasoning to KI-173, which already
	 * switched R3RCheckChainFoldedDirection() (train_cmd.cpp) to the moving
	 * direction. */
	if (moving_front->track != TRACK_BIT_DEPOT && moving_back->track != TRACK_BIT_DEPOT) {
		const Direction front_dir = moving_front->GetMovingDirection();
		const TileIndexDiffC delta = TileIndexDiffCByDir(front_dir);
		const int rel_x = TileX(tile_rev) - TileX(tile);
		const int rel_y = TileY(tile_rev) - TileY(tile);
		if (rel_x * delta.x + rel_y * delta.y > 0) {
			return false;
		}
	}
	int reverse_penalty = 0;

	/* Consider whether the train might back up at reduced speed. */
	if (_settings_game.difficulty.train_flip_reverse_allowed == TrainFlipReversingAllowed::None && !v->Last()->CanLeadTrain()
			&& moving_front->track != TRACK_BIT_DEPOT && moving_back->track != TRACK_BIT_DEPOT) {
		if (!v->vehicle_flags.Test(VehicleFlag::DrivingBackwards)) {
			/* We're currently driving forwards at full speed, and would rather not reverse if possible. */
			reverse_penalty += DRIVING_BACKWARDS_PENALTY;
		} else {
			/* We're currently driving backwards slowly, prefer reversing. */
			reverse_penalty -= DRIVING_BACKWARDS_PENALTY;
		}
	}

	if (moving_front->track & TRACK_BIT_WORMHOLE) {
		/* front in tunnel / on bridge */
		DiagDirection dir_into_wormhole = GetTunnelBridgeDirection(tile);

		/* Current position of the train in the wormhole */
		TileIndex cur_tile = TileVirtXY(moving_front->x_pos, moving_front->y_pos);

		/* Add distance to drive in the wormhole as penalty for the forward path, i.e. bonus for the reverse path
		 * Note: Negative penalties are ok for the start tile. */
		if (TrackdirToExitdir(td) == dir_into_wormhole) {
			reverse_penalty += DistanceManhattan(cur_tile, tile) * YAPF_TILE_LENGTH;
		} else {
			reverse_penalty -= DistanceManhattan(cur_tile, tile) * YAPF_TILE_LENGTH;
		}
	}

	if (moving_back->track & TRACK_BIT_WORMHOLE) {
		/* back in tunnel / on bridge */
		DiagDirection dir_into_wormhole = GetTunnelBridgeDirection(tile_rev);

		/* Current position of the last wagon in the wormhole */
		TileIndex cur_tile = TileVirtXY(moving_back->x_pos, moving_back->y_pos);

		/* Add distance to drive in the wormhole as penalty for the revere path. */
		if (TrackdirToExitdir(td_rev) == dir_into_wormhole) {
			reverse_penalty -= DistanceManhattan(cur_tile, tile_rev) * YAPF_TILE_LENGTH;
		} else {
			reverse_penalty += DistanceManhattan(cur_tile, tile_rev) * YAPF_TILE_LENGTH;
		}
	}

	return YapfTrainCheckReverse(v, tile, td, tile_rev, td_rev, reverse_penalty);
}

bool YapfTrainCheckDepotReverse(const Train *v, TileIndex forward_depot, TileIndex reverse_depot)
{
	int reverse_penalty = 1;
	if (_settings_game.difficulty.train_flip_reverse_allowed == TrainFlipReversingAllowed::None && !v->Last()->CanLeadTrain()) {
		/* Apply penalties to prefer driving out in forward direction. */
		if (v->vehicle_flags.Test(VehicleFlag::DrivingBackwards)) {
			/* Prefer reverse depot. */
			reverse_penalty = -DRIVING_BACKWARDS_PENALTY;
		} else {
			/* Prefer forward depot. */
			reverse_penalty = DRIVING_BACKWARDS_PENALTY;
		}
	}

	return YapfTrainCheckReverse(v, forward_depot, DiagDirToDiagTrackdir(GetRailDepotDirection(forward_depot)),
			reverse_depot, DiagDirToDiagTrackdir(GetRailDepotDirection(reverse_depot)), reverse_penalty);
}

FindDepotData YapfTrainFindNearestDepot(const Train *v, int max_penalty)
{
	const Train *moving_back = v->GetMovingBack();

	PBSTileInfo origin = FollowTrainReservation(v, nullptr, FollowTrainReservationFlag::OkayUnused);
	TileIndex last_tile = moving_back->tile;
	/* R3R (KI-107): never feed an invalid trackdir into ReverseTrackdir()
	 * (assertion at track_func.h:249); see YapfTrainCheckReverse(). A chain end
	 * without trackdir cannot start a two-way depot search. */
	const Trackdir td_back = moving_back->GetVehicleTrackdir();
	if (unlikely(td_back == INVALID_TRACKDIR)) return FindDepotData();
	Trackdir td_rev = ReverseTrackdir(td_back);

	return _settings_game.pf.forbid_90_deg
		? CYapfAnyDepotRailNo90::stFindNearestDepotTwoWay(v, origin.tile, origin.trackdir, last_tile, td_rev, max_penalty, YAPF_INFINITE_PENALTY)
		: CYapfAnyDepotRail::stFindNearestDepotTwoWay(v, origin.tile, origin.trackdir, last_tile, td_rev, max_penalty, YAPF_INFINITE_PENALTY);
}

bool YapfTrainFindNearestSafeTile(const Train *v, TileIndex tile, Trackdir td, bool override_railtype)
{
	return _settings_game.pf.forbid_90_deg
		? CYapfAnySafeTileRailNo90::stFindNearestSafeTile(v, tile, td, override_railtype)
		: CYapfAnySafeTileRail::stFindNearestSafeTile(v, tile, td, override_railtype);
}

/**
 * Find the track to take when approaching a waiting consist to couple with.
 * @param v The train to find a track for.
 * @param dont_reserve Whether to skip making a reservation.
 * @return The track to take, or #INVALID_TRACK if no path was found.
 */
/**
 * R3R (KI-190): throttle the "no path" couple scan.
 *
 * A locomotive holding a GOTO_COUPLE order whose consist has not turned up (or
 * whose one candidate is filtered out by the couple whitelist) used to run the
 * full-map couple pathfinder on every single tick: YAPF walks the whole reachable
 * network, which the probes recorded as 16271 "PFD" lines in a single session
 * (73% of the log) and which also is the CPU part of the cost, for a locomotive
 * that is only parked and waiting.
 *
 * The interesting state only changes when the locomotive itself moves, turns
 * around or advances its order, so remember the last outcome per vehicle: as long
 * as the last search came back empty, answer the next 7 calls with "no path"
 * without searching at all. A consist that becomes available is therefore picked
 * up within a handful of ticks instead of immediately, and everything else stays
 * as it was, because a successful search clears the hold again.
 */
struct R3RCoupleScanState {
	uint64_t empty_tick = 0; ///< Tick of the last search that came back empty.
	bool holding = false;    ///< Whether the retry throttle is currently armed.
};

static std::map<int, R3RCoupleScanState> _r3r_couple_scan_state;
static const uint R3R_COUPLE_SCAN_RETRY = 8;

/**
 * Try to skip the upcoming couple search for this vehicle.
 *
 * R3R (第 246 轮 / 第 4 项): the window is measured against `_tick_counter`, not
 * against a per-machine count of calls. The old form decremented a counter once
 * per call, so on a machine that issued the same commands but reached this code
 * a different number of times (a client that joined or loaded mid-session, a
 * different amount of pathfinder traffic before the same tick) the throttle
 * expired after a different number of *ticks*. The throttle decides whether a
 * locomotive searches for a coupling target at all, and the search decides where
 * it books a path, so the two machines could end up with different reservations.
 * A tick-based window is the same on every machine. `_tick_counter` is part of
 * the savegame and advanced by the game loop on every machine, and the anchor
 * (the tick of the last empty search) is itself derived from it.
 *
 * @param v The train whose search is about to run.
 * @param dont_reserve Whether the search would be a "look, do not book" pass.
 * @return 0 if the search must run, otherwise the number of calls still skipped.
 */
static uint R3RCoupleScanHold(const Train *v, bool dont_reserve)
{
	R3RCoupleScanState &st = _r3r_couple_scan_state[(int)v->index.base()];
	if (!st.holding) return 0;
	const uint64_t age = (uint64_t)_tick_counter - st.empty_tick;
	if (age >= (uint64_t)R3R_COUPLE_SCAN_RETRY) {
		st.holding = false;
		return 0;
	}
	return (uint)(R3R_COUPLE_SCAN_RETRY - age);
}

/**
 * R3R (第 271 轮): 上一次 YapfTrainCoupleTrack() 的 INVALID_TRACK 是不是
 * "本轮被节流开关跳过"造成的。
 *
 * 现场（build/R3R_debug.log）：
 *   CPL-SKIP veh=21 tile=205,273 orderType=16 dontReserve=0 retryIn=8 holdAge=0
 *   RESV-GC veh=21 tile=205,267 track=0x1 why=free-path
 *   RESV-LEDGER-FORGET veh=21 why=free-path mask=0x1 released=95 kept=0 phase=choose-track
 *
 * 节流（R3RCoupleScanHold：空搜索后 8 tick 内不再搜）把 INVALID_TRACK 交回去，
 * 而 ChooseTrainTrack() 只看到"没找到可挂车底"，于是执行 KI-316 的
 * FreeTrainTrackReservation() + MarkTrainAsStuck()，把已经铺好的一整段预留
 * （现场 95 格）连同账本一起清掉。玩家看到的"明明已经铺了预留，走过去之前又被
 * 神秘销毁，导致无法达速"就是这一段：每 8 tick 清一次，车永远只能走到预留末端。
 *
 * 节流跳过不改变任何地图状态，因此既不能撤销预留，也不该把车标成 stuck；
 * 保持现状、下一 tick 再判断即可。
 */
static std::map<int, uint64_t> _r3r_couple_skipped_tick;

/**
 * Whether the couple search for @p v was skipped by the retry throttle on this tick.
 * Callers must not treat that as "no coupling target exists".
 * @param v The locomotive whose search is in question (nullptr safe).
 */
bool R3RCoupleSearchSkipped(const Train *v)
{
	if (v == nullptr) return false;
	const auto it = _r3r_couple_skipped_tick.find((int)v->index.base());
	return it != _r3r_couple_skipped_tick.end() && it->second == (uint64_t)_tick_counter;
}

/** Remember whether this couple search found a path, so an empty result can be retried less eagerly. */
static void R3RCoupleScanResult(const Train *v, bool found)
{
	R3RCoupleScanState &st = _r3r_couple_scan_state[(int)v->index.base()];
	if (found) {
		st.holding = false;
	} else {
		st.holding = true;
		st.empty_tick = (uint64_t)_tick_counter;
	}
}

/**
 * Find the track to take when approaching a waiting consist to couple with.
 * @param v The train to find a track for.
 * @param dont_reserve Whether to skip making a reservation.
 * @return The track to take, or #INVALID_TRACK if no path was found.
 */
/* R3R（第 531 轮, R-531-A）：挂接入口，镜像原生 YapfTrainChooseTrack 的形状。
 *
 * 旧签名 YapfTrainCoupleTrack(v, dont_reserve) 不带格与可走位，是因为挂接寻路
 * 自己从 v->tile 推起点。改用原生管线后，起点与可走位必须由调用方（ChooseTrainTrack）
 * 给出 —— 与普通寻路完全一致。
 *
 * record_answer=false：C-2 口径（玩家 R-531-B）。答案本的键是 v->dest_tile
 * （订单车站），而挂接的目的地是会合点格，照抄会拿错路径，故挂接不进答案本。
 * 段缓存照常启用（不再 DisableCache）。 */
Track YapfTrainCoupleChooseTrack(const Train *v, TileIndex tile, DiagDirection enterdir, TrackBits tracks,
		bool &path_found, bool reserve_track, PBSTileInfo *target, TileIndex *dest)
{
	/* R3R（第 531 轮, R-531-A）：8 tick 空搜索节流原样保留（从旧入口 YapfTrainCoupleTrack 迁来）。
	 * 语义不变：命中节流 ⇒ 记"本轮未搜"，返回 INVALID_TRACK，让上层 R3RCoupleSearchSkipped()
	 * 能区分"跳过"与"没目标"。 */
	const uint hold = R3RCoupleScanHold(v, reserve_track);
	if (hold != 0) {
		_r3r_couple_skipped_tick[(int)v->index.base()] = (uint64_t)_tick_counter;
		path_found = false;
		return INVALID_TRACK;
	}
	/* A real search ran this tick, so any stale "was skipped" stamp is gone. */
	_r3r_couple_skipped_tick.erase((int)v->index.base());

	path_found = false;
	/* R3R (第 572 轮, KI-790): **这里才是挂接寻路的真实入口。**
	 * `FindNearestCoupleTrain()` 只剩回退路径在用；主入口是本函数。
	 * 不开这个开关，挂接寻路器就失去"伙伴的位是空气"豁免（KI-345/KI-503/KI-566），
	 * 会退化成挂不上。闸门只覆盖本次调用，普通行驶预留一律不受影响。 */
	struct R3RCouplePfScope {
		R3RCouplePfScope() { R3RSetCouplePfReserving(true); }
		~R3RCouplePfScope() { R3RSetCouplePfReserving(false); }
	} r3r_couple_pf_scope;
	Trackdir td_ret = _settings_game.pf.forbid_90_deg
		? CYapfCoupleRailNo90::stChooseRailTrack(v, tile, enterdir, tracks, path_found, reserve_track, target, dest)
		: CYapfCoupleRail::stChooseRailTrack(v, tile, enterdir, tracks, path_found, reserve_track, target, dest);

	R3RCoupleScanResult(v, td_ret != INVALID_TRACKDIR);

	return (td_ret != INVALID_TRACKDIR) ? TrackdirToTrack(td_ret) : FindFirstTrack(tracks);
}

/* R3R（第 531 轮, R-531-A）：旧入口 YapfTrainCoupleTrack(v, dont_reserve) 已删除。
 *
 * 它带的是"自己从 v->tile 推起点、自己跑 stFindNearestCoupleTrain"的老模型，
 * 收敛到原生管线后不再需要。节流与跳过标记已迁入 YapfTrainCoupleChooseTrack()。
 * 回退方式改为：把 CYapfCoupleRail / CYapfCoupleRailNo90 的 TfollowT 换回
 * CYapfFollowCoupleRailT，并恢复本函数（两者都还留在 git 历史里）。 */

/** if any track changes, this counter is incremented - that will invalidate segment cost cache */
int CSegmentCostCacheBase::s_rail_change_counter = 0;

void YapfCheckRailSignalPenalties()
{
	bool negative = false;
	int p0 = _settings_game.pf.yapf.rail_look_ahead_signal_p0;
	int p1 = _settings_game.pf.yapf.rail_look_ahead_signal_p1;
	int p2 = _settings_game.pf.yapf.rail_look_ahead_signal_p2;
	for (int i = 0; i < (int) _settings_game.pf.yapf.rail_look_ahead_max_signals; i++) {
		if (p0 + i * (p1 + i * p2) < 0) negative = true;
	}
	if (negative) {
		Debug(misc, 0, "Settings: pf.yapf.rail_look_ahead_signal_p0, pf.yapf.rail_look_ahead_signal_p1, pf.yapf.rail_look_ahead_signal_p2 and pf.yapf.rail_look_ahead_max_signal "
				"are set to incorrect values (i.e. resulting in negative penalties), negative penalties will be truncated");
	}
}
