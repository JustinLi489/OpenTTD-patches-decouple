/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file couple_group.cpp R3R: couple groups -- the hard whitelist for coupling. */

#include "stdafx.h"
#include "couple_group.h"

#include "train.h"
#include "vehicle_base.h"
#include "depot_map.h"
#include "station_map.h"
#include "group.h"
#include "order_base.h"
#include "tracerestrict.h"
#include "core/pool_func.hpp"

#include <string_view>

#include "safeguards.h"

CoupleGroupPool _couplegroup_pool("CoupleGroup");
INSTANTIATE_POOL_METHODS(CoupleGroup)

/**
 * R3R: find the vehicle which carries the couple group of the segment that
 * contains \a v.
 *
 * A segment is delimited by the SegmentFront marker; the leading segment of a
 * chain carries no marker of its own and belongs to the chain head instead.
 * The group is stored on that single vehicle only, so the group always travels
 * with its segment, however the chain is re-ordered later on (Q3).
 *
 * @param v Any vehicle of the segment, may be nullptr.
 * @return The vehicle owning the segment's group, or nullptr if \a v is nullptr.
 */
template <typename T>
static T *R3RGetCoupleGroupCarrier(T *v)
{
	if (v == nullptr) return nullptr;
	for (T *p = v; p != nullptr; p = p->Previous()) {
		if (p->IsSegmentFront()) return p;
	}
	return v->First();
}

/**
 * R3R: is \a v the vehicle which carries the couple group of its segment?
 * @param v Vehicle to test, may be nullptr.
 * @return whether \a v is a segment head.
 */
static bool R3RIsCoupleGroupCarrier(const Train *v)
{
	return v != nullptr && (v->Previous() == nullptr || v->IsSegmentFront());
}

/**
 * R3R: the vehicle of the segment which follows \a t.
 *
 * The segment ends before the next vehicle carrying the SegmentFront marker, so
 * a segment keeps all of its cars (and therefore its couple groups) even when
 * the chain is re-ordered by a coupling flip: only the order inside the segment
 * changes, never its vehicle set.
 *
 * @param t Vehicle to step from.
 * @return The next vehicle of the same segment, or nullptr at the segment end.
 */
template <typename T>
static T *R3RNextSegmentVehicle(T *t)
{
	if (t->Next() == nullptr) return nullptr;
	T *next = T::From(t->Next());
	return next->IsSegmentFront() ? nullptr : next;
}

/**
 * R3R: move the couple groups of a segment onto its head vehicle.
 *
 * The group travels with the segment (Q3), but the vehicle which heads the
 * segment may change (e.g. after a coupling flip) while the mask stays where it
 * was written. Reading unions the whole segment, so the assignment is never
 * lost; normalising before a write keeps the mask from spreading over the
 * segment and makes "remove" and "clear" deterministic.
 *
 * @param v Any vehicle of the segment.
 */
static void R3RNormaliseCoupleGroupsOfSegment(Train *v)
{
	Train *head = R3RGetCoupleGroupCarrier(v);
	if (head == nullptr) return;

	CoupleGroupMask groups = COUPLE_GROUP_MASK_NONE;
	for (Train *t = head; t != nullptr; t = R3RNextSegmentVehicle(t)) groups |= t->couple_groups;
	for (Train *t = head; t != nullptr; t = R3RNextSegmentVehicle(t)) t->couple_groups = COUPLE_GROUP_MASK_NONE;
	head->couple_groups = groups;
}

bool R3RIsValidCoupleGroup(CoupleGroupID group)
{
	return group != INVALID_COUPLE_GROUP && CoupleGroup::GetIfValid(group) != nullptr;
}

/**
 * R3R: drop the bits of \a mask which do not refer to an existing group.
 * @param mask Group set to sanitise.
 * @return The sanitised set.
 */
static CoupleGroupMask R3RSanitiseCoupleGroupMask(CoupleGroupMask mask)
{
	CoupleGroupMask result = COUPLE_GROUP_MASK_NONE;
	for (uint i = 0; i < R3R_COUPLE_GROUP_MASK_BITS; i++) {
		const CoupleGroupMask bit = CoupleGroupMask(1) << i;
		if ((mask & bit) != 0 && R3RIsValidCoupleGroup(CoupleGroupID(static_cast<uint16_t>(i)))) result |= bit;
	}
	return result;
}

/* Defined below, next to its documentation. */
static CoupleGroupMask R3RAddCoupleGroupAncestors(CoupleGroupMask groups);

/**
 * R3R (第 224 轮 / KI-336 选项 2): the groups through which \a a and \a b may meet.
 *
 * Both arguments are the *stored* (explicit) masks; the ancestors are added in
 * here, exactly once per side, and on the other side only:
 *
 *     match(a,b) = (E(a) & A(b)) | (A(a) & E(b))
 *
 * with E = stored and A = stored + ancestors. A group therefore counts only when
 * one side was really put into it and the other side is in it or in one of its
 * sub groups. Sharing a mere ancestor is not enough: the sibling sub groups A1
 * and A2 stay incompatible, and so do an uncle and his nephew -- their common
 * ancestor never enters either side's E. See KI-336.
 */
static CoupleGroupMask R3RCoupleGroupMatchingSet(CoupleGroupMask a, CoupleGroupMask b)
{
	const CoupleGroupMask a_eff = R3RAddCoupleGroupAncestors(a);
	const CoupleGroupMask b_eff = R3RAddCoupleGroupAncestors(b);
	return (a & b_eff) | (a_eff & b);
}

bool R3RCoupleGroupMasksCompatible(CoupleGroupMask a, CoupleGroupMask b)
{
	/* Q2 + R3R (第 224 轮 / KI-336 拍板 ② 后半): every segment without an
	 * assigned group forms one single implicit group, so two unassigned segments
	 * may couple amongst themselves, while an unassigned segment never couples
	 * with an explicitly assigned group. This is the *same company* rule; the
	 * cross-company gate below never lets the implicit group through. */
	if (a == COUPLE_GROUP_MASK_NONE && b == COUPLE_GROUP_MASK_NONE) return true;
	/* Q5 + R3R (第 224 轮 / KI-336 选项 2): direct line only, see
	 * R3RCoupleGroupMatchingSet(). */
	return R3RCoupleGroupMatchingSet(a, b) != COUPLE_GROUP_MASK_NONE;
}

bool R3RCoupleGroupMasksAllowCrossCompany(CoupleGroupMask a, CoupleGroupMask b)
{
	/* R3R (第 224 轮 / KI-336 拍板 ②): across companies the two sides have to
	 * match exactly like within one company (same direct-line rule), and on top of
	 * that at least one of the matching groups has to be open for other companies.
	 * Two unassigned segments have an empty matching set, so the implicit group can
	 * never carry a company boundary -- which is what the player asked for. */
	const CoupleGroupMask shared = R3RCoupleGroupMatchingSet(a, b);
	if (shared == COUPLE_GROUP_MASK_NONE) return false;

	for (uint i = 0; i < R3R_COUPLE_GROUP_MASK_BITS; i++) {
		const CoupleGroupMask bit = CoupleGroupMask(1) << i;
		if ((shared & bit) == 0) continue;
		const CoupleGroup *cg = CoupleGroup::GetIfValid(CoupleGroupID(static_cast<uint16_t>(i)));
		/* R3R (D6-①+D6-③): the two savegame bits which back the one "open for
		 * other companies" switch are always read as one, so a group written by
		 * an older build (which only knew one half) counts as open as well. */
		if (cg != nullptr && cg->AllowsOthers()) return true;
	}
	return false;
}

uint32_t R3RGetCoupleGroupFlags(CoupleGroupID group)
{
	const CoupleGroup *cg = CoupleGroup::GetIfValid(group);
	return cg != nullptr ? cg->flags : 0;
}

uint R3RSetCoupleGroupAllowOthers(CoupleGroupID group, bool allow_others)
{
	CoupleGroup *cg = CoupleGroup::GetIfValid(group);
	if (cg == nullptr) return 0;

	/* Both halves of the switch always move together (D6-①+D6-③): opening the
	 * group lets other companies join it *and* couples their segments across
	 * the company boundary, and each half on its own would be either useless
	 * (joining without being able to couple) or unreachable (coupling without
	 * anybody being able to join). See #CoupleGroup::CGF_ALLOW_OTHERS. */
	const uint32_t mask = static_cast<uint32_t>(CoupleGroup::CGF_ALLOW_OTHERS);

	if (allow_others) {
		cg->flags |= mask;
		return 0;
	}

	cg->flags &= ~mask;

	/* Withdrawing the authorisation also takes the foreign members out of the
	 * group: a group which is not open is invisible to the other companies,
	 * so a segment left behind would sit in a group its company can neither
	 * select nor leave anymore. Segments of the owner itself always stay, and
	 * nothing is decoupled here -- only the membership is withdrawn, so a chain
	 * which is already running keeps running. */
	const CoupleGroupMask bit = R3RCoupleGroupBit(group);
	if (bit == COUPLE_GROUP_MASK_NONE) return 0;

	uint evicted = 0;
	for (Train *t : Train::Iterate()) {
		/* Only the head of a segment carries the mask. */
		if (!R3RIsCoupleGroupCarrier(t)) continue;
		if (t->owner == cg->owner) continue;
		/* R3R (第 146 轮 / 需求叁改): the *stored* mask decides who has to leave --
		 * a segment which only reaches this group through its parent has nothing to
		 * clear here, it is handled by the detach below. */
		if ((R3RGetCoupleGroupsOfSegment(t) & bit) == COUPLE_GROUP_MASK_NONE) continue;
		R3RRemoveCoupleGroupFromSegment(t, group);
		evicted++;
	}

	/* R3R (第 146 轮 / 需求叁改): the hierarchy is a membership relation now, so a
	 * group which is closed again must also let go of the *foreign* sub groups hanging
	 * below it: they would keep inheriting this group through a parent they can no
	 * longer even see (so their owner could not remove that parent any more either).
	 * Only the direct children are detached, the tree below them is their owner's
	 * own business. */
	uint detached = 0;
	for (CoupleGroup *other : CoupleGroup::Iterate()) {
		if (other->owner == cg->owner || other->parent != group) continue;
		other->parent = INVALID_COUPLE_GROUP;
		detached++;
	}
	
	return evicted;
}

CoupleGroupMask R3RGetCoupleGroupsOfSegment(const Train *v)
{
	if (v == nullptr) return COUPLE_GROUP_MASK_NONE;
	const Train *head = R3RGetCoupleGroupCarrier(v);
	if (head == nullptr) return COUPLE_GROUP_MASK_NONE;

	CoupleGroupMask groups = COUPLE_GROUP_MASK_NONE;
	for (const Train *t = head; t != nullptr; t = R3RNextSegmentVehicle(t)) groups |= t->couple_groups;
	/* Dangling references (e.g. a hand edited savegame) behave like "no group". */
	return R3RSanitiseCoupleGroupMask(groups);
}

/**
 * R3R (第 146 轮 / 需求叁改): add the ancestors of every group in \a groups.
 *
 * The stored mask holds the groups a segment was explicitly put into; a segment
 * of the sub group 石头 whose parent is 滚木 is also a train of 滚木, so every
 * *read* which asks "is this segment in that group" adds the whole parent chain.
 */
static CoupleGroupMask R3RAddCoupleGroupAncestors(CoupleGroupMask groups)
{
	CoupleGroupMask result = groups;
	for (uint i = 0; i < R3R_COUPLE_GROUP_MASK_BITS; i++) {
		if ((groups & (CoupleGroupMask(1) << i)) == 0) continue;
		/* Walked defensively: a hand edited savegame may contain a cycle, which is
		 * also why R3RGetCoupleGroupDepth() caps its walk. */
		CoupleGroupID cur = R3RGetCoupleGroupParent(CoupleGroupID(static_cast<uint16_t>(i)));
		for (uint steps = 0; cur != INVALID_COUPLE_GROUP && steps < R3R_COUPLE_GROUP_MASK_BITS; steps++) {
			result |= R3RCoupleGroupBit(cur);
			cur = R3RGetCoupleGroupParent(cur);
		}
	}
	return result;
}

CoupleGroupMask R3RGetEffectiveCoupleGroupsOfSegment(const Train *v)
{
	return R3RAddCoupleGroupAncestors(R3RGetCoupleGroupsOfSegment(v));
}

void R3RAddCoupleGroupToSegment(Train *v, CoupleGroupID group)
{
	const CoupleGroupMask bit = R3RCoupleGroupBit(group);
	if (bit == COUPLE_GROUP_MASK_NONE) return;
	R3RNormaliseCoupleGroupsOfSegment(v);
	Train *head = R3RGetCoupleGroupCarrier(v);
	if (head != nullptr) head->couple_groups |= bit;
}

void R3RRemoveCoupleGroupFromSegment(Train *v, CoupleGroupID group)
{
	const CoupleGroupMask bit = R3RCoupleGroupBit(group);
	if (bit == COUPLE_GROUP_MASK_NONE) return;
	R3RNormaliseCoupleGroupsOfSegment(v);
	Train *head = R3RGetCoupleGroupCarrier(v);
	if (head != nullptr) head->couple_groups &= ~bit;
}

void R3RClearCoupleGroupsOfSegment(Train *v)
{
	R3RNormaliseCoupleGroupsOfSegment(v);
	Train *head = R3RGetCoupleGroupCarrier(v);
	if (head != nullptr) head->couple_groups = COUPLE_GROUP_MASK_NONE;
}

/**
 * R3R (KI-306 round 202; KI-336 round 224): probe for the couple group whitelist.
 *
 * Since round 224 the whitelist is consulted for *every* same-company candidate
 * (the stored group sets are compared unconditionally), so this sits on a hot path:
 * the couple pathfinder asks it for every tile of every back-walk. Hence the
 * throttle -- one line per (coupler,target) id pair and only when the verdict
 * actually changes, a table capped at 64 pairs, and unknown pairs stay silent once
 * it is full (the earlier version wrote unconditionally in that case, which would
 * flood the log within seconds now). Key = coupler<<16 | target; the table is
 * deliberately not saved (pure diagnostics).
 *
 * NOTE: do not name a parameter `cdecl` -- MSVC's windows headers
 * (`#define cdecl __cdecl`) turn it into the calling convention keyword and the
 * file stops compiling with C2059 __cdecl. `coupler_decl` / `target_decl` it is.
 */
static bool R3RCoupleAllowedIgnoringPairOrder(const Train *coupler, const Train *target, const Order &order)
{
	if (coupler == nullptr || target == nullptr) return false;

	/* R3R (KI-165): the order's own destination is the first half of the permit.
	 *
	 * A GOTO_COUPLE order stores the station (or depot) the consist waits at --
	 * that is what "go to and couple" picks in the order window and what the
	 * order list prints ("go to and couple at <station>"). The destination was
	 * never consulted when candidates were resolved, so any platform or depot
	 * holding a waiting consist was accepted. Observed 2026-09-22: loco veh=0
	 * held GOTO_COUPLE station 0 (60,48-60,51) but was routed to station 2
	 * (60,58-60,61) and reported COUPLE-OK there, merely because the waiting
	 * consist stood at station 2 -- exactly the "it coupled where it has no
	 * order to couple" complaint.
	 *
	 * This function is the one place both remaining resolution levels ask: the
	 * couple pathfinder's destination test (yapf_destrail.hpp PfDetectDestination,
	 * now snapshot-only) and the arrival gate in TrainCoupleHandler
	 * (R3RCanCoupleNow -> reject=dest-mismatch). (R3R 第 528 轮: the back-walk
	 * safety test in yapf_rail.cpp is gone -- the back-walk no longer pre-judges
	 * reachability, so it no longer asks this question at all.)
	 * Enforcing it here therefore keeps "the target the path was planned for" and
	 * "the coupling that is finally executed" in agreement. */
	if (order.IsType(OT_GOTO_COUPLE)) {
		const DestinationID dest = order.GetDestination();
		if (order.GetCoupleIsDepot()) {
			/* Depot order: only a candidate standing on a tile of the named depot
			 * is refused here. A candidate in a depot or on the approach track
			 * just outside the depot mouth (which is no longer a depot tile) keeps
			 * the old tile-agnostic behaviour -- that track is where a consist
			 * regularly waits, and a "couple at depot" order cannot name it.
			 *
			 * R3R (KI-288, round 188): 「非车库格一律放行」是个洞 —— 它把**车站
			 * 站台**也放了进来。观测 2026-10-01：机车 veh=26 执行
			 * GOTO_COUPLE→车库 1,11（DEPOT-ARR destTx=1 destTy=11 destDepot=1），
			 * 却停在车站格 4,11，把刚在**同一格**解下来的车底 23 挂上
			 * （COUPLE-OK loco=26 ... tx=4 ty=11）—— 命令写在车库、挂接点在车站。
			 * 站台永远不属于任何车库，所以这里是"目的地不匹配"的另一种形态，
			 * 与下面车站分支对称。车库门口那段接近轨道仍是普通轨道，不受影响。
			 * 见 train_cmd.cpp 的 R3RCoupleTargetAtOrderStation()（必须同步）。 */
			if (IsRailDepotTile(target->tile) && GetDepotIndex(target->tile) != dest.ToDepotID()) return false;
			if (IsRailStationTile(target->tile)) return false;
		} else {
			/* Station order: a candidate parked at some *other* station is not a
			 * candidate at all. Candidates in a depot, or off any permanent way,
			 * are untouched -- see R3RCoupleTargetAtOrderStation() in
			 * train_cmd.cpp, which labels the rejection and must stay in sync. */
			if (IsRailStationTile(target->tile) && GetStationIndex(target->tile) != dest.ToStationID()) return false;
		}
	}

	/* R3R (KI-170): 「临时挂接分组」。
	 *
	 * 玩家口径：机车 A 属于真分组"石头"，车底 B 属于真分组"滚木"；A 执行的那条
	 * 「前往挂接」命令带着属性"滚木"，于是 A 在命令执行期间"暂时同时属于滚木和
	 * 石头" —— 就是参与挂接的那个段的有效分组 = 它自己的真分组 ∪ 命令指定的那个
	 * 真分组。因此它挂得上滚木组的车底，而分组无交集的照样被白名单拒绝：这不是
	 * "万能放行"，只是临时多了一个真实身份。
	 * （第 109 轮曾把这道白名单整体废除、第 202 轮 KI-306 又把它收窄成"命令声明了
	 * 临时分组才启用"，两者均已被第 224 轮 KI-336 的拍板撤回，见下方闸门。）
	 *
	 * 这层身份完全由命令派生，不写进段的数据（段上仍然只有"石头"），命令一被推进掉
	 * （挂接成功，见 train_cmd.cpp 的 Couple() / CGRP-FAKE-DESTROY）就随之消失。
	 * 命令里的分组被删掉时按"不指定"处理（R3RIsValidCoupleGroup()），与没写属性等价。
	 *
	 * 跨公司那道独立闸门(D6-①)照常用合并后的分组集判定：临时并入一个开放的真分组
	 * 时效果与真的属于该组一致，并入一个不对外的组则依旧跨不过公司边界。
	 *
	 * R3R (第 224 轮 / KI-336 选项 2): 这里取**存储的（显式）**集合，不再预先并入祖先。
	 * 祖先由 R3RCoupleGroupMasksCompatible() / R3RCoupleGroupMasksAllowCrossCompany()
	 * 自己补，而且只算到对面那一侧（`match = (E(a) & A(b)) | (A(a) & E(b))`）——
	 * 若在这里就各自展开成 `A`，兄弟子组 A1/A2 会因为共同的祖先 A 重新判成相容。 */
	CoupleGroupMask coupler_groups = R3RGetCoupleGroupsOfSegment(coupler);
	CoupleGroupMask target_groups = R3RGetCoupleGroupsOfSegment(target);
	bool coupler_declared_temp = false;
	bool target_declared_temp = false;
	/* R3R (第 609 轮, KI-839): 读临时分组时把「执行副本 current_order」与
	 * 「有效订单表当前条」**都**算上（任一给出有效分组即并入）。
	 *
	 * 原因：临时分组是订单属性（xdata），current_order 只是它在进入该命令那一刻的
	 * 拷贝；GOTO_COUPLE / WAIT_COUPLE 在执行期间不会重新拷贝（ProcessOrders 对两者
	 * 都直接 return false）。旧版在命令已执行后再改临时分组，副本就停在旧值 0；
	 * 两侧若一侧先设完才进命令（副本=G）、另一侧后改（副本=0），掩码就成了
	 * (G, 0) 而不相交，配对被拒。另外库内等待方 current_order 恒为 OT_NOTHING
	 * （KI-699）。改从订单表当前条取，副本新旧/是否进过 ProcessOrders 都不再影响判据。 */
	auto r3r_add_coupler_temp = [&](const Order *o) {
		if (o == nullptr || !o->IsType(OT_GOTO_COUPLE)) return;
		const CoupleGroupID temp_group = o->GetCoupleTempGroup();
		if (R3RIsValidCoupleGroup(temp_group)) {
			coupler_groups |= R3RCoupleGroupBit(temp_group);
			coupler_declared_temp = true;
		}
	};
	r3r_add_coupler_temp(&order);
	if (coupler != nullptr) {
		const OrderList *const r3r_coupler_ol = coupler->GetEffectiveOrders();
		if (r3r_coupler_ol != nullptr) r3r_add_coupler_temp(r3r_coupler_ol->GetOrderAt(coupler->cur_real_order_index));
	}
	/* R3R (第 143 轮, KI-225): 等待挂接的车底也能在它的 WAIT_COUPLE 命令上声明一个
	 * 临时分组，语义与机车侧的 GOTO_COUPLE 对称——"我在等人按这个分组来接我"。
	 * 于是跨公司那道闸门（下面）能同时看见双方声明的分组：机车声明组 A、等待车底声明
	 * 组 B，只要 A 与 B 有交集（且该组对其它公司开放）就能跨公司挂上，不需要任何一方
	 * 真的把自己的段落进对方的真挂接分组里。
	 * 这里按整条等待链取（链头的命令），不受"只有承载命令的段"限制：等待的是整列车。
	 * 命令里的分组被删掉时按"不指定"处理（R3RIsValidCoupleGroup()）。 */
	if (target != nullptr) {
		const Train *wait_head = Train::From(target->First());
		if (wait_head != nullptr) {
			auto r3r_add_wait_temp = [&](const Order *o) {
				if (o == nullptr || !o->IsType(OT_WAIT_COUPLE)) return;
				const CoupleGroupID wait_group = o->GetCoupleTempGroup();
				if (R3RIsValidCoupleGroup(wait_group)) {
					target_groups |= R3RCoupleGroupBit(wait_group);
					target_declared_temp = true;
				}
			};
			r3r_add_wait_temp(&wait_head->current_order);
			const OrderList *const wait_ol = wait_head->GetEffectiveOrders();
			if (wait_ol != nullptr) r3r_add_wait_temp(wait_ol->GetOrderAt(wait_head->cur_real_order_index));
		}
	}

	/* R3R (第 224 轮 / KI-336 拍板 ②): 分组白名单**无条件**生效：无论同公司还是跨公司，
	 * 都要"相同挂接分组"才允许挂接（玩家 2026-10-08 口径）。
	 *
	 * 历史（两条都已被本轮撤回，保留供追溯）：
	 *   - 第 109 轮 (2026-09-24) 把常规分组的白名单整体废除（"废除常规分组和路签对挂接的
	 *     影响"），理由是分组是玩家组织车队的账目，当成挂接许可会让"忘记把车底加进同一
	 *     分组"表现成"机车到了站台找不到挂接目标"；真正该管住目标的是 KI-182 的一对一
	 *     配对锁。
	 *   - 第 202 轮 (KI-306) 把白名单收窄成"**命令显式声明了临时挂接分组**时才启用"，
	 *     用来治"设了与没设完全一样"（机车被自己车库里的无分组车底吸住）。
	 *   玩家 2026-10-08 明确要求回到"无论公司都要相同挂接分组"，故两条作废；KI-182 的配对锁
	 *   照旧在最外层叠加（本函数只看分组与目的地）。
	 *
	 * 判据 = R3RCoupleGroupMasksCompatible()（选项 2，只认直系：同组 / 父子 / 祖孙）：
	 *   - 只放进 A1 的车 × 只放进 A2 的车（A1、A2 是 A 的子组）⇒ **拒**（只共享祖先 A）；
	 *     "舅舅 × 外甥"、"舅公 × 旁系晚辈"同理拒（见 R3RCoupleGroupMatchingSet() 注释）；
	 *   - 放进 A 的车 × 放进 A1 的车 ⇒ **可挂**；
	 *   - 同公司两方都无分组 ⇒ **可挂**（同一个隐式组）；一边有分组一边没有 ⇒ **拒**；
	 *   - 跨公司两方都无分组 ⇒ **拒**（隐式组不是任何人显式拥有的组，跨不过公司边界）。
	 *
	 * 临时挂接分组 (GetCoupleTempGroup, KI-170 / KI-225) 语义不变：它只是给本方掩码多并进
	 * 一个真实分组位（上面已合并），再走同一判据——不再是"启用开关"，也不再是万能放行。
	 * 于是"声明滚木的机车能挂上滚木（或其子/父组）的车底"，而挂不上只有"滚木"以外分组的车底。
	 *
	 * 被拒候选按既有语义上报为"这里没有等待的车底"，机车继续找别的候选；到点仍找不到就
	 * 走 KI-193 的 COUPLE-DEST-EMPTY，即**原地无限等待、保留订单**（第 112 轮口径）。
	 * `R3R_COUPLE_DEST_IDLE_LIMIT`=500 只是搜索节流与等待心跳的周期，**不跳命令**
	 * （第 227 轮勘误：第 212 轮曾写"满 500 tick 后跳过命令"，该行为从未保留）。
	 *
	 * 注意：本函数是现存两个解析层级共用的唯一判据（yapf_destrail.hpp 的目的地测试、
	 * train_cmd.cpp 的到点闸门），所以这一处改动对两者同时生效。
	 * R3R 第 528 轮：原第三层（yapf_rail.cpp 的回溯安全测试）已删——回溯不再预判
	 * 可达性，也就不会再问这个问题。 */

	/* R3R (D6-①): the company boundary is a second, independent gate. Two
	 * segments of different companies need a matching group (same direct-line rule
	 * as within one company) *and* off that matching set at least one group has to
	 * be opened for other companies. A rejected candidate is reported upstream as
	 * "no waiting consist here", so a locomotive never couples across companies
	 * by accident and simply keeps looking for another candidate. */
	if (coupler->owner != target->owner) {
		return R3RCoupleGroupMasksAllowCrossCompany(coupler_groups, target_groups);
	}

	const bool compatible = R3RCoupleGroupMasksCompatible(coupler_groups, target_groups);
	
	return compatible;
}

bool R3RCoupleAllowedIgnoringPair(const Train *coupler, const Train *target)
{
	if (coupler == nullptr || target == nullptr) return false;
	return R3RCoupleAllowedIgnoringPairOrder(coupler, target, coupler->current_order);
}

bool R3RCoupleAllowedIgnoringPair(const Train *coupler, const Train *target, const Order *couple_order)
{
	if (coupler == nullptr || target == nullptr || couple_order == nullptr) return false;
	return R3RCoupleAllowedIgnoringPairOrder(coupler, target, *couple_order);
}

/**
 * R3R (KI-182): the chain head stored in one half of a pair flag, if it is
 * still a live chain head. A lock whose counterpart has been rearranged away
 * (the stored index is no longer a head, or not a train at all) counts as gone.
 */
static Train *R3RResolveCouplePairHalf(VehicleID id)
{
	if (id == VehicleID::Invalid()) return nullptr;
	Train *other = Train::GetIfValid(id);
	if (other == nullptr) return nullptr;
	Train *other_head = Train::From(other->First());
	if (other_head == nullptr || other_head->index != id) return nullptr;
	return other_head;
}

bool R3RCouplePairMatches(const Train *coupler, const Train *target)
{
	if (coupler == nullptr || target == nullptr) return false;
	const Train *c = Train::From(coupler->First());
	const Train *t = Train::From(target->First());
	if (c == nullptr || t == nullptr) return false;
	return c->r3r_couple_target == t->index && t->r3r_couple_requester == c->index;
}

/**
 * R3R (第 579 轮, KI-818): the rendezvous snapshot value -- one tile of the
 * platform line ("到发线") the waiting consist stands on.
 *
 * 玩家口径：快照就是「等挂列车所在站台到发线上任意一格」。链头最常用，但车底
 * 可能整条停在站台上而链头恰好在连接轨上，所以逐节找第一格站台格。
 * 车底不在任何站台格上（库内停放 / 连接轨 / 普通区间）时返回 INVALID_TILE，
 * 表示本次挂接没有"排"可锚，终点判定回落动态扫描。
 *
 * 只读地图；不查预留、不看订单目的地 —— 与"谁占着这一格"无关。
 */
static TileIndex R3RCoupleSnapTileOf(const Train *t)
{
	if (t == nullptr) return INVALID_TILE;
	for (const Train *w = t; w != nullptr; w = w->Next()) {
		if (IsRailStationTile(w->tile)) return w->tile;
	}
	return INVALID_TILE;
}

Train *R3RGetCouplePairPartner(const Train *v)
{
	if (v == nullptr) return nullptr;
	const Train *head = Train::From(v->First());
	if (head == nullptr) return nullptr;

	/* Active half: this chain stores the consist it has locked onto. */
	Train *partner = R3RResolveCouplePairHalf(head->r3r_couple_target);
	if (partner != nullptr && partner->r3r_couple_requester != head->index) partner = nullptr;

	/* Passive half: this chain stores the locomotive which locked onto it. */
	if (partner == nullptr) {
		partner = R3RResolveCouplePairHalf(head->r3r_couple_requester);
		if (partner != nullptr && partner->r3r_couple_target != head->index) partner = nullptr;
	}
	return partner;
}

bool R3RHasCouplePair(const Train *v)
{
	if (v == nullptr) return false;
	const Train *head = Train::From(v->First());
	if (head == nullptr) return false;
	return head->r3r_couple_target != VehicleID::Invalid() || head->r3r_couple_requester != VehicleID::Invalid();
}

bool R3RPairCoupleTargets(Train *coupler, Train *target)
{
	if (coupler == nullptr || target == nullptr) return false;
	Train *c = Train::From(coupler->First());
	Train *t = Train::From(target->First());
	if (c == nullptr || t == nullptr || c == t) return false;

	/* Drop whatever either side was locked to before, so no chain is left
	 * pointing at a consist which has just been handed to somebody else. */
	R3RUnpairCoupleTargets(c);
	R3RUnpairCoupleTargets(t);

	c->r3r_couple_target = t->index;
	t->r3r_couple_requester = c->index;
	/* R3R (第 579 轮, KI-818)：终点快照与配对锁**同生**。
	 *
	 * 玩家口径：锁一建立快照就该存在，值 = 等挂列车所在站台到发线上任意一格。
	 * 此前快照是寻路对象里的局部成员（每次寻路现算、返回即销毁），于是
	 * "锁在、快照不在"是常态：库内等待车底、车库型挂接、以及任何一次寻路被撤销
	 * 的场合都取不到锚点，挂接寻路只能退回逐格动态扫描 —— 现场表现就是
	 * "配对成功却找不到路线"。现在锚点由锁本身持有，寻路只读。 */
	const TileIndex snap = R3RCoupleSnapTileOf(t);
	c->r3r_couple_snap_tile = snap;
	t->r3r_couple_snap_tile = snap;
	return true;
}

void R3RUnpairCoupleTargets(Train *v)
{
	if (v == nullptr) return;
	Train *head = Train::From(v->First());
	if (head == nullptr) return;

	/* Clear the counter half first: once our own fields are gone the partner
	 * can no longer be found through them. */
	Train *partner = R3RGetCouplePairPartner(head);
	if (partner != nullptr) {
		if (partner->r3r_couple_target == head->index) partner->r3r_couple_target = VehicleID::Invalid();
		if (partner->r3r_couple_requester == head->index) partner->r3r_couple_requester = VehicleID::Invalid();
		/* R3R (第 579 轮, KI-818)：快照与锁**同灭**。这是"快照残留"的唯一防线：
		 * 锁一销毁，两端（主动方与被动方）的锚点格都必须立刻归零，否则
		 * "拆掉配对锁再重新配对"时，新的寻路会读到上一轮留下的旧到发线。 */
		partner->r3r_couple_snap_tile = INVALID_TILE;
	}
	head->r3r_couple_target = VehicleID::Invalid();
	head->r3r_couple_requester = VehicleID::Invalid();
	head->r3r_couple_snap_tile = INVALID_TILE;
}

/**
 * R3R (第 580 轮, KI-819): 配对锁有效、但会合点快照为空时，就地补齐它。
 *
 * 玩家现场（`Tredean Transport, 1953-02-26.sav`，veh 218 主动方 / veh 164 被动方）：
 * 双向配对锁成立、几何完全畅通，机车却每 tick `found=0` 原地不动，`CPLDBG` 显示
 * `snap=-1`。原因是第 528 轮把 `PfDetectDestination()` 的动态回退链整块删掉了：
 * **快照不成立 ⇒ 任何目的地都不接受 ⇒ found=0**。而快照只在
 * `R3RPairCoupleTargets()` 里写一次，下面两条路径都会留下"有锁、无快照"的死态：
 *   ① 旧存档（没有 `couple_snap_tile` 键）读回来是 INVALID_TILE，而锁是从存档
 *      恢复的 ⇒ `R3REnsureCouplePair()` 走稳态分支直接 return，永不重建；
 *   ② 配对当时车底还没停进站台格（`R3RCoupleSnapTileOf()` 返回 INVALID_TILE），
 *      之后车底才进站台 —— 同样没有第二次机会。
 *
 * 所以每轮配对扫描在稳态里调用本函数：只在快照为空时重算（O(链长)），一旦取到
 * 站台格就写回**两端**，之后不再有任何开销。车底还没进站台就什么都不做，下一轮再试。
 *
 * 只写这两个字段，不碰锁本身：锁的生命周期仍是唯一权威。
 *
 * @param coupler 主动方（任一节）。
 * @param target  被动方（任一节）。
 */
void R3RRefreshCoupleSnapTile(Train *coupler, Train *target)
{
	if (coupler == nullptr || target == nullptr) return;
	Train *const c = Train::From(coupler->First());
	Train *const t = Train::From(target->First());
	if (c == nullptr || t == nullptr || c == t) return;
	if (c->r3r_couple_snap_tile != INVALID_TILE && t->r3r_couple_snap_tile != INVALID_TILE) return;

	const TileIndex snap = R3RCoupleSnapTileOf(t);
	if (snap == INVALID_TILE) return;   /* 车底还没进站台：下一轮再试 */
	c->r3r_couple_snap_tile = snap;
	t->r3r_couple_snap_tile = snap;
}

bool R3RCoupleAllowed(const Train *coupler, const Train *target)
{
	/* R3R (KI-182): the pair flag -- "已有耦合目标" -- is the outer gate.
	 *
	 * A locomotive which has locked onto a consist only ever drives to and
	 * couples onto that consist, and a consist which is somebody's target is
	 * nobody else's candidate. Every level of the resolution asks this one
	 * function (pathfinder destination, back-walk safety, arrival gate), so the
	 * lock cannot be bypassed by any of them. */
	if (!R3RCouplePairMatches(coupler, target)) return false;
	return R3RCoupleAllowedIgnoringPair(coupler, target);
}

/**
 * R3R (第 623 轮, KI-852): 提前配对窗口内链头"临时属于"的挂接分组。
 *
 * 窗口内列车跑的是锚点/中间命令（不是 OT_GOTO_COUPLE 本身），但配对扫描已经按
 * 未来那条挂接命令（带合法锚点的 OT_GOTO_COUPLE）的目的地与临时分组在找对象；
 * 显示/身份读取也应继承同一条未来挂接命令的临时挂接分组。
 * 判据与 train_cmd.cpp 的 R3RCouplePrepWindowOrder() 同构：
 * here = (cur - anchor + num) % num < span = (couple - anchor + num) % num（含锚点本身）。
 */
static CoupleGroupID R3RGetCouplePrepWindowTempGroup(const Train *head)
{
	const OrderList *const ol = head->GetEffectiveOrders();
	if (ol == nullptr) return INVALID_COUPLE_GROUP;
	const uint num = ol->GetNumOrders();
	if (num < 2) return INVALID_COUPLE_GROUP;
	const uint cur = head->cur_real_order_index;
	if (cur >= num) return INVALID_COUPLE_GROUP;

	for (uint step = 1; step < num; step++) {
		const VehicleOrderID cidx = static_cast<VehicleOrderID>((cur + step) % num);
		const Order *const couple = ol->GetOrderAt(cidx);
		if (couple == nullptr || !couple->IsType(OT_GOTO_COUPLE)) continue;
		if (!couple->HasCouplePrepAnchor()) continue;
		if (!R3RCouplePrepAnchorValid(ol, cidx)) continue;

		const uint anchor = couple->GetCouplePrepAnchor();
		const uint span = (cidx + num - anchor) % num;
		const uint here = (cur + num - anchor) % num;
		if (here < span) {
			const CoupleGroupID group = couple->GetCoupleTempGroup();
			return R3RIsValidCoupleGroup(group) ? group : INVALID_COUPLE_GROUP;
		}
	}
	return INVALID_COUPLE_GROUP;
}

CoupleGroupID R3RGetTempCoupleGroup(const Train *v)
{
	if (v == nullptr) return INVALID_COUPLE_GROUP;

	/* The order which carries the group is the head's: ProcessOrders() ticks
	 * only the chain head and R3RCoupleAllowed() reads that vehicle's
	 * current_order (see the comment there). R3R (KI-225): a waiting consist
	 * carries the group on its WAIT_COUPLE order, which is the symmetric half
	 * of the same handshake. */
	const Train *head = Train::From(v->First());
	if (head == nullptr) return INVALID_COUPLE_GROUP;

	/* Only the segment which carries the order gets the group; the segments
	 * coupled on further back keep the groups they really have. */
	if (R3RGetCoupleGroupCarrier(v) != head) return INVALID_COUPLE_GROUP;

	/* R3R (第 609 轮, KI-839): current_order 副本可能落后于订单表（命令执行期间
	 * 改过临时分组、库内停放时副本为 OT_NOTHING 等），所以先看有效订单表的当前条，
	 * 它不是挂接/等待命令或没写分组时再看 current_order 副本。 */
	const Order *couple_order = nullptr;
	const OrderList *const ol = head->GetEffectiveOrders();
	if (ol != nullptr) {
		const Order *const list_order = ol->GetOrderAt(head->cur_real_order_index);
		if (list_order != nullptr &&
				(list_order->IsType(OT_GOTO_COUPLE) || list_order->IsType(OT_WAIT_COUPLE)) &&
				R3RIsValidCoupleGroup(list_order->GetCoupleTempGroup())) {
			couple_order = list_order;
		}
	}
	if (couple_order == nullptr && (head->current_order.IsType(OT_GOTO_COUPLE) || head->current_order.IsType(OT_WAIT_COUPLE))) {
		couple_order = &head->current_order;
	}
	if (couple_order == nullptr) {
		/* R3R (第 623 轮, KI-852): 提前配对窗口内继承未来挂接命令的临时挂接分组。
		 * 当前条本身不是挂接/等待挂接时（锚点或中间命令）才回落到窗口。 */
		const Order *const cur_list_order = (ol != nullptr) ? ol->GetOrderAt(head->cur_real_order_index) : nullptr;
		const bool on_couple_order = head->current_order.IsType(OT_GOTO_COUPLE) || head->current_order.IsType(OT_WAIT_COUPLE) ||
				(cur_list_order != nullptr && (cur_list_order->IsType(OT_GOTO_COUPLE) || cur_list_order->IsType(OT_WAIT_COUPLE)));
		if (!on_couple_order) return R3RGetCouplePrepWindowTempGroup(head);
		return INVALID_COUPLE_GROUP;
	}

	/* A group the order names but which no longer exists counts as "none". */
	const CoupleGroupID group = couple_order->GetCoupleTempGroup();
	return R3RIsValidCoupleGroup(group) ? group : INVALID_COUPLE_GROUP;
}

bool R3RHasTempCoupleGroup(const Train *v)
{
	return R3RGetTempCoupleGroup(v) != INVALID_COUPLE_GROUP;
}

bool R3RGetChainScheduleOwner(const Train *v, const Train **owner, uint *index, uint *total)
{
	if (owner != nullptr) *owner = nullptr;
	if (index != nullptr) *index = 0;
	if (total != nullptr) *total = 0;
	if (v == nullptr) return false;

	const Train *best = nullptr;
	uint best_pos = 0;
	uint num_segments = 0;

	for (const Train *t = Train::From(v->First()); t != nullptr; ) {
		/* A segment starts at the chain head and at every SegmentFront marker. */
		if (t->Previous() == nullptr || t->IsSegmentFront()) {
			num_segments++;
			if (best == nullptr || t->r3r_priority < best->r3r_priority) {
				best = t;
				best_pos = num_segments;
			}
		}
		const Vehicle *next = t->Next();
		t = (next != nullptr) ? Train::From(next) : nullptr;
	}

	if (total != nullptr) *total = num_segments;
	if (owner != nullptr) *owner = best;
	if (index != nullptr) *index = (best != nullptr) ? best_pos : 0;
	return true;
}

bool R3RGetSegmentPosition(const Train *v, uint *index, uint *total)
{
	if (index != nullptr) *index = 0;
	if (total != nullptr) *total = 0;
	if (v == nullptr) return false;

	/* The segment which contains v; found by walking back to its segment head. */
	const Train *self_head = R3RGetCoupleGroupCarrier(v);

	const Train *head = Train::From(v->First());
	uint num_segments = 0;
	uint self_pos = 0;

	for (const Train *t = head; t != nullptr; ) {
		if (t->Previous() == nullptr || t->IsSegmentFront()) {
			num_segments++;
			if (t == self_head) self_pos = num_segments;
		}
		const Vehicle *next = t->Next();
		t = (next != nullptr) ? Train::From(next) : nullptr;
	}

	if (total != nullptr) *total = num_segments;
	if (index != nullptr) *index = self_pos;
	return true;
}

/**
 * R3R (第 653 轮, 需求3): 一个段的「自有原始排程」指针。
 *
 * 修法 D 之后自有表恒在 `orders`（跟随只体现为 r3r_follow_orders）；旧档的
 * 借用布局把借来的表放在 `orders`、自有表停在 `orders_backup`，这里兼认。
 */
static const OrderList *R3RSegmentOwnScheduleOf(const Vehicle *seg)
{
	if (seg == nullptr) return nullptr;
	if (seg->r3r_orders_borrowed && !seg->IsR3RFollower() && seg->orders_backup != nullptr) {
		return seg->orders_backup;
	}
	return (seg->orders != nullptr) ? seg->orders : seg->orders_backup;
}

/** R3R (第 653 轮, 需求3): 取一个段的「分配来的排程」与「借用排程」两个指针。 */
static void R3RSegmentAssignedBorrowedOf(const Vehicle *seg, const OrderList *&assigned, bool &parked, const OrderList *&borrowed)
{
	assigned = nullptr;
	parked = false;
	borrowed = nullptr;
	if (seg == nullptr) return;

	/* 指针二：第 654 轮五层模型——段级独立「分配得排程」优先；旧调度池层作为兼容
	 * 回退（跑着时在 follow_orders + follow_pool，耦合期间挂起在 r3r_pool_orders）。 */
	if (seg->r3r_assigned_orders != nullptr) {
		assigned = seg->r3r_assigned_orders;
	} else if (seg->r3r_follow_pool && seg->r3r_follow_orders != nullptr) {
		assigned = seg->r3r_follow_orders;
	} else if (seg->r3r_pool_orders != nullptr) {
		assigned = seg->r3r_pool_orders;
		parked = true;
	}
	/* 指针三：耦合借用（跟着别段的表，且不是调度池表）。玩家 2026-12-29 纠正：
	 * 非链头段没有借用得排程（恒为空），所以只有链头才可能报告借用。旧档借用
	 * 布局把借来的表放在 orders。 */
	if (seg == seg->First()) {
		if (seg->r3r_follow_orders != nullptr && !seg->r3r_follow_pool) {
			borrowed = seg->r3r_follow_orders;
		} else if (!seg->IsR3RFollower() && seg->r3r_orders_borrowed && seg->orders_backup != nullptr) {
			borrowed = seg->orders;
		}
	}
}

std::vector<R3RSegmentScheduleInfo> R3RGetChainSegmentSchedules(const Vehicle *chain)
{
	std::vector<R3RSegmentScheduleInfo> out;
	if (chain == nullptr) return out;
	const Vehicle *const first = chain->First();
	if (first == nullptr) return out;

	std::vector<const Vehicle *> heads;
	for (const Vehicle *v = first; v != nullptr; v = v->Next()) {
		if (v == first || Train::From(v)->IsSegmentFront()) heads.push_back(v);
	}
	out.reserve(heads.size());
	for (size_t i = 0; i < heads.size(); i++) {
		R3RSegmentScheduleInfo info{};
		info.seg = heads[i];
		info.index = static_cast<uint>(i + 1);
		info.total = static_cast<uint>(heads.size());
		info.own = R3RSegmentOwnScheduleOf(info.seg);
		R3RSegmentAssignedBorrowedOf(info.seg, info.assigned, info.assigned_parked, info.borrowed);
		out.push_back(info);
	}
	return out;
}

std::vector<R3RSegmentScheduleInfo> R3RGetAllSegmentSchedules()
{
	std::vector<R3RSegmentScheduleInfo> out;
	for (const Train *t : Train::Iterate()) {
		if (t->Previous() != nullptr) continue; // 只看链头
		std::vector<R3RSegmentScheduleInfo> segs = R3RGetChainSegmentSchedules(t);
		out.insert(out.end(), segs.begin(), segs.end());
	}
	return out;
}

bool R3RChainSpansCompanies(const Vehicle *v, Owner company)
{
	if (v == nullptr) return false;

	bool has_company = false;
	bool has_foreign = false;
	for (const Vehicle *t = v->First(); t != nullptr; t = t->Next()) {
		if (t->owner == company) {
			has_company = true;
		} else {
			has_foreign = true;
		}
		if (has_company && has_foreign) return true;
	}
	return false;
}

bool R3RIsFrozenForeignSegment(const Vehicle *v, Owner company)
{
	/* A vehicle of our own company is never frozen, and neither is one which is
	 * merely parked on our tracks: the freeze only exists inside a chain which
	 * was actually coupled across the company boundary. */
	if (v == nullptr || v->owner == company) return false;
	return R3RChainSpansCompanies(v, company);
}

bool R3RChainSpansAnyCompanies(const Vehicle *v)
{
	if (v == nullptr) return false;
	const Vehicle *const head = v->First();
	const Owner first_owner = head->owner;
	for (const Vehicle *t = head; t != nullptr; t = t->Next()) {
		if (t->owner != first_owner) return true;
	}
	return false;
}

Owner R3RGetChainControlOwner(const Vehicle *v)
{
	if (v == nullptr) return INVALID_OWNER;
	const Train *ctrl = nullptr;
	if (v->type == VehicleType::Train && R3RGetChainScheduleOwner(Train::From(v), &ctrl, nullptr, nullptr) && ctrl != nullptr) {
		return ctrl->owner;
	}
	return v->First()->owner;
}

uint R3RCountSegmentsInCoupleGroup(CoupleGroupID group)
{
	const CoupleGroupMask bit = R3RCoupleGroupBit(group);
	uint count = 0;
	for (const Train *t : Train::Iterate()) {
		if (!R3RIsCoupleGroupCarrier(t)) continue;
		/* R3R (第 146 轮 / 需求叁改): 子组的段也算在本组里 —— 列表上显示的"段数"
		 * 就是"挂在这一支下面的所有车"，与乘客看到的成员关系一致。 */
		const CoupleGroupMask groups = R3RGetEffectiveCoupleGroupsOfSegment(t);
		if (group == INVALID_COUPLE_GROUP) {
			/* The implicit group is formed by every unassigned segment. */
			if (groups == COUPLE_GROUP_MASK_NONE) count++;
		} else if (bit != COUPLE_GROUP_MASK_NONE && (groups & bit) != COUPLE_GROUP_MASK_NONE) {
			count++;
		}
	}
	return count;
}

uint R3RCountCoupleGroups(CoupleGroupMask groups)
{
	uint count = 0;
	for (uint i = 0; i < R3R_COUPLE_GROUP_MASK_BITS; i++) {
		if ((groups & (CoupleGroupMask(1) << i)) == 0) continue;
		if (CoupleGroup::GetIfValid(CoupleGroupID(static_cast<uint16_t>(i))) != nullptr) count++;
	}
	return count;
}

std::string R3RGetCoupleGroupsNameList(CoupleGroupMask groups)
{
	std::string result;
	for (uint i = 0; i < R3R_COUPLE_GROUP_MASK_BITS; i++) {
		if ((groups & (CoupleGroupMask(1) << i)) == 0) continue;
		const CoupleGroup *cg = CoupleGroup::GetIfValid(CoupleGroupID(static_cast<uint16_t>(i)));
		if (cg == nullptr) continue;
		if (!result.empty()) result += '+';
		result += cg->name;
	}
	return result;
}

const char *R3RGetCoupleGroupName(CoupleGroupID group)
{
	const CoupleGroup *cg = CoupleGroup::GetIfValid(group);
	return cg != nullptr ? cg->name.c_str() : nullptr;
}

CoupleGroupID R3RGetCoupleGroupParent(CoupleGroupID group)
{
	const CoupleGroup *cg = CoupleGroup::GetIfValid(group);
	return cg != nullptr ? cg->parent : INVALID_COUPLE_GROUP;
}

uint R3RGetCoupleGroupDepth(CoupleGroupID group)
{
	uint depth = 0;
	/* 旧档里可能残留历史环，所以给步数一个硬上限，绝不让界面绘制陷进去。 */
	for (CoupleGroupID cur = R3RGetCoupleGroupParent(group);
			cur != INVALID_COUPLE_GROUP && depth < MAX_LENGTH_COUPLE_GROUP_NAME_CHARS;
			cur = R3RGetCoupleGroupParent(cur)) {
		depth++;
	}
	return depth;
}

bool R3RCanCoupleGroupHaveParent(CoupleGroupID group, CoupleGroupID parent)
{
	if (!R3RIsValidCoupleGroup(group)) return false;
	if (parent == INVALID_COUPLE_GROUP) return true; // 变回顶层组永远合法
	if (!R3RIsValidCoupleGroup(parent) || parent == group) return false;

	/* 顺着拟定的父组往上走：撞到自己就是成环。步数上限同样是为了防旧档里的历史环。 */
	uint steps = 0;
	for (CoupleGroupID cur = parent; cur != INVALID_COUPLE_GROUP && steps <= MAX_LENGTH_COUPLE_GROUP_NAME_CHARS; steps++) {
		if (cur == group) return false;
		cur = R3RGetCoupleGroupParent(cur);
	}
	return true;
}

void R3RUnassignCoupleGroup(CoupleGroupID group)
{
	const CoupleGroupMask bit = R3RCoupleGroupBit(group);
	if (bit == COUPLE_GROUP_MASK_NONE) return;
	/* Clear the bit everywhere: the mask is normally on the segment head only,
	 * but a segment head change may have left a copy behind on another car. */
	for (Train *t : Train::Iterate()) t->couple_groups &= ~bit;
}

bool R3RCoupleGroupIsVisibleTo(const CoupleGroup *group, Owner company)
{
	if (group == nullptr) return false;
	/* Groups without an owner (created by a server console/script) are public. */
	if (group->owner == OWNER_NONE || group->owner == company) return true;
	/* D6-③: a group which the owner opened for other companies is listed for
	 * every company, otherwise nobody would ever find a group they are allowed
	 * to join. */
	return group->AllowsOthers();
}

bool R3RCoupleGroupIsManageable(const CoupleGroup *group, Owner company)
{
	if (group == nullptr) return false;
	return group->owner == company;
}

bool R3RCoupleGroupIsJoinableBy(const CoupleGroup *group, Owner company)
{
	if (group == nullptr) return false;
	/* D6-③: the owner may always fill its own group, every other company only
	 * once the owner opened it for them. The vehicle which is being assigned is
	 * checked separately by the command, so this never grants rights over the
	 * rolling stock of somebody else (D3). */
	return group->owner == company || group->AllowsOthers();
}

void AfterLoadCoupleGroups()
{
	for (Train *t : Train::Iterate()) {
		const CoupleGroupMask groups = R3RSanitiseCoupleGroupMask(t->couple_groups);
		if (groups != t->couple_groups) t->couple_groups = groups;
	}

	/* R3R (第 144 轮 / 需求叁): 父组必须指向一个活着的组，且不能成环。旧存档没有这个
	 * 字段（读出来是 0，0 又恰好是个合法下标），损坏的层级也要在这里断掉 —— 否则
	 * R3RGetCoupleGroupDepth() 与界面绘制会一直踩一个已经不存在的组。 */
	for (CoupleGroup *cg : CoupleGroup::Iterate()) {
		if (cg->parent == INVALID_COUPLE_GROUP) continue;
		if (!R3RCanCoupleGroupHaveParent(cg->index, cg->parent)) {
			cg->parent = INVALID_COUPLE_GROUP;
		}
	}
}

/* R3R (第 292 轮 / KI-463): defined in group_cmd.cpp; declared here by hand so this stays
 * a .cpp-only change. */
uint R3RSetSegmentGroupID(Train *v, GroupID new_g);

/**
 * R3R（第 292 轮 / KI-463，玩家口径 C-3）：读档收尾按**段**校正列车分组，并收敛挂接分组。
 *
 * 列车分组的口径已经反转：分组属于段，不再属于整列车。于是这里与 train_cmd.cpp 的
 * R3RNormaliseChainGroups() 一样，只逐段把第 144 轮「整链推平」停放的分组还给该段（并清空备份），
 * 再把每段内部统一到该段自己的分组 —— **绝不**把整链推平到控制段。
 *
 * 挂接分组（第 433 轮 / KI-627）：口径已改为「分组属于段」—— 耦合/解挂/车库拖动/读档
 * 都**不再**改写任何一段的挂接分组（第 159 轮 / q-2=肆 的全链并集广播已废除）。
 *
 * 与提交点版本的差别只有两点：
 *  - 面向整张地图遍历（读档时所有车辆刚建好），而不是单条链；
 *  - 不做 num_vehicle 簿记 —— 它由紧随其后的 GroupStatistics::UpdateAfterLoad() 整表重算，
 *    连 R3RSetSegmentGroupID 顺带维护的 num_engines 也一并被重算覆盖。
 *
 * 调用点（saveload/afterload.cpp）必须夹在 AfterLoadVehiclesPhase2() 之后、
 * GroupStatistics::UpdateAfterLoad() 之前：前者保证 orders 这条 REF 指针已经修正
 * （读档时 CGVR 的 post 钩子太早，那时表里还是裸序号，绝不能解引用），后者是统计口径。
 * 世界刚刚从文件读出来，这里只应与一处不一致的存档对上；正常存档零命中。
 */
static void R3RSegmentReconcileRows(const char *tag);

/**
 * R3R（第 293 轮 / KI-464）：Vehicle::group_id_backup 里的分组副本算不算"真分组"。
 *
 * DEFAULT_GROUP(65534，"未分组")是个合法值，旧口径（第 144~291 轮整链推平、以及
 * 第 292 轮 R3RParkTrainGroupID 未设防时）确实会把它停进副本。但它**不能**当作可归还的
 * 分组：归还时会把这一段玩家后来设的分组冲掉，段行随即被回收，界面就读到
 * 0xFFFF/65535（玩家报的"解挂之后有个列车编号跑到 65535"）。
 */
static bool R3RIsParkedGroupUsable(GroupID g)
{
	return g != GroupID::Invalid() && g != DEFAULT_GROUP;
}

void R3RNormaliseChainGroupsAfterLoad()
{
	uint chains = 0;
	uint group_fixes = 0;

	for (Train *t : Train::Iterate()) {
		if (t->Previous() != nullptr || !(t->IsFrontEngine() || t->IsFrontWagon())) continue;
		chains++;

		/* 列车分组：逐段取回 / 逐段统一，与 train_cmd.cpp 的 R3RNormaliseChainGroups() 同口径。 */
		for (Train *s = t; s != nullptr; ) {
			if (s->Previous() == nullptr || s->IsSegmentFront()) {
				GroupID parked = s->group_id_backup;
				/* 第 293 轮 / KI-464：DEFAULT_GROUP 副本不是"真分组"，丢弃它、保留段头活值。 */
				if (parked != GroupID::Invalid() && !R3RIsParkedGroupUsable(parked)) {
					s->group_id_backup = GroupID::Invalid();
					parked = GroupID::Invalid();
				}
				if (parked != GroupID::Invalid()) {
					if (R3RSetSegmentGroupID(s, parked) != 0) group_fixes++;
					s->group_id_backup = GroupID::Invalid();
				} else {
					/* GroupID::Invalid() 不是活值，统一归到"未分组"以免界面显示 65535。 */
					const GroupID own = (s->group_id == GroupID::Invalid()) ? DEFAULT_GROUP : s->group_id;
					if (R3RSetSegmentGroupID(s, own) != 0) group_fixes++;
				}
			}
			Vehicle *next = s->Next();
			s = (next != nullptr) ? Train::From(next) : nullptr;
		}

		/* 挂接分组（第 433 轮 / KI-627，玩家口径：分组属于段）：与 train_cmd.cpp 的
		 * R3RNormaliseChainGroups() 同口径 —— 这里**不再**做全链并集广播，每段保留自己那份。
		 * 只留一个只读汇总，读档后可在日志里核对每段的掩码是否与存档逐字一致。 */
		CoupleGroupMask union_mask = COUPLE_GROUP_MASK_NONE;
		uint nseg = 0;
		for (Train *s = t; s != nullptr; ) {
			if (s->Previous() == nullptr || s->IsSegmentFront()) {
				union_mask |= R3RGetCoupleGroupsOfSegment(s);
				nseg++;
			}
			Vehicle *next = s->Next();
			s = (next != nullptr) ? Train::From(next) : nullptr;
		}
		
	}

	/* R3R (第 156 轮 / 落地清单 ⑦): the rows of the R3SG chunk are restored verbatim, so
	 * a savegame written between two commit points can carry rows which no car claims
	 * (or cars whose row is empty). Reconcile them now that both the cars and their
	 * order lists are fully in memory; see R3RSegmentReconcileRows(). */
	R3RSegmentReconcileRows("load");
}

/*
 * R3R (第 152 轮): the segment identity table.
 *
 * One row per segment (see #R3RSegmentRecord), addressed by #Vehicle::r3r_segment_id.
 * The table is deliberately a flat std::vector indexed by the ID itself: looking
 * up a segment is then one array index plus a bounds check, with no hashing and
 * no traversal, which is what lets the identity be queried from the hot paths
 * without a cost worth measuring. IDs are recycled through a free list, so the
 * vector stays as large as the highest ID still in use rather than as large as
 * the number of segments ever created.
 *
 * Lifetime rules which the rest of R3R must respect:
 *  - A row is created by R3RSegmentAlloc() (or materialised by the R3SG loader)
 *    and destroyed by R3RSegmentFree(). Slots are never removed from the vector.
 *  - The returned pointer is valid only until the next R3RSegmentAlloc() /
 *    R3RSegmentGetOrCreate(), which may grow (and therefore move) the vector.
 *    Callers which hold a row across such a call must re-fetch it by ID.
 *  - Freeing a row must never free the order list it points at: the list is
 *    owned by the R3R schedule machinery (or by a car), and a borrowed row only
 *    ever held a reference to somebody else's list.
 */

/** R3R (第 152 轮): segment rows by ID. Slot #R3R_SEGMENT_NONE is never handed out, so the table is never empty. */
static std::vector<R3RSegmentRecord> _r3r_segments(1);

/* R3R (第 246 轮 / U-4): the LIFO free list that used to live here is gone. IDs
 * are now handed out by scanning for the lowest free slot -- see R3RSegmentAlloc()
 * for why the allocation order had to stop depending on the release order. */

size_t R3RSegmentPoolSize()
{
	return _r3r_segments.size();
}

R3RSegmentRecord *R3RSegmentGet(uint16_t id)
{
	if (id == R3R_SEGMENT_NONE || id >= _r3r_segments.size()) return nullptr;
	R3RSegmentRecord &rec = _r3r_segments[id];
	return rec.in_use ? &rec : nullptr;
}

R3RSegmentRecord *R3RSegmentGetOrCreate(uint16_t id)
{
	if (id == R3R_SEGMENT_NONE || id > R3R_SEGMENT_ID_MAX) return nullptr;
	if (id >= _r3r_segments.size()) _r3r_segments.resize(static_cast<size_t>(id) + 1);

	R3RSegmentRecord &rec = _r3r_segments[id];
	if (!rec.in_use) {
		rec = R3RSegmentRecord{};
		rec.in_use = true;
	}
	return &rec;
}

uint16_t R3RSegmentAlloc()
{
	/* R3R (第 246 轮 / U-4): hand out the *lowest* free slot instead of the top of
	 * a LIFO free list. A full search of the GUI and list code finds no ordering
	 * or comparison on segment IDs -- they are only ever compared for equality
	 * and used to index this table -- so both schemes are semantically
	 * equivalent. The difference only shows up under desync: a LIFO list makes
	 * the ID a segment receives depend on the *order* in which earlier segments
	 * happened to be released, so two machines that free the same set of
	 * segments in a different order hand out different IDs, and every ID ends up
	 * in the segment rows and in the savegame. With a lowest-free scan the ID is
	 * a pure function of the set of live segments. The scan is bounded by the
	 * pool size and this path only runs when a segment is created (couple,
	 * decouple, depot edit, load), never per tick. */
	for (size_t id = 1; id < _r3r_segments.size(); id++) {
		if (_r3r_segments[id].in_use) continue;
		R3RSegmentRecord &rec = _r3r_segments[id];
		rec = R3RSegmentRecord{};
		rec.in_use = true;
		return static_cast<uint16_t>(id);
	}

	if (_r3r_segments.size() > R3R_SEGMENT_ID_MAX) return R3R_SEGMENT_NONE;
	const uint16_t id = static_cast<uint16_t>(_r3r_segments.size());
	_r3r_segments.emplace_back();

	R3RSegmentRecord &rec = _r3r_segments[id];
	rec = R3RSegmentRecord{};
	rec.in_use = true;
	return id;
}

void R3RSegmentFree(uint16_t id)
{
	R3RSegmentRecord *rec = R3RSegmentGet(id);
	if (rec == nullptr) return;

	/* R3R (第 246 轮): clearing in_use is all that is needed now --
	 * R3RSegmentAlloc() finds this slot again by itself, and the moment of
	 * release no longer decides which ID the next segment gets. */
	*rec = R3RSegmentRecord{};
}

void R3RSegmentTableReset()
{
	_r3r_segments.clear();
	_r3r_segments.emplace_back();
}

/**
 * R3R (第 536 轮, KI-720): 一张订单表即将被销毁时，摘掉所有指向它的 R3R 侧引用。
 *
 * 为什么需要：OrderList::FreeChain() 判断"还有谁在用"时只问车辆
 * (R3RFindOrderListReferrer() 扫 orders / orders_backup / r3r_follow_orders)。
 * 段身份表的 #R3RSegmentRecord::orders 与 #Vehicle::r3r_pool_orders 不在它的视线里，
 * 于是"只被段行指着的表"会被 delete，段行随即留下悬空指针。
 *
 * 后果不是崩溃而是**假 desync**：R3RUpdateStateChecksum() 会读
 * `rec->orders->index.base()`，那是已 free 内存里的残留字节，两端堆内容不同
 * （客户端后加入，分配历史不同）⇒ 校验和分叉 ⇒ 原生判定"不同步"并把客户端踢掉。
 * 2026-11-28 的三份服务端日志正是这个形态：同一段行 `seg id=1`
 * 服务端 orders=93、客户端 orders=65257，而 OrderList 池编号上限是 64000
 * （src\order_type.h 的 PoolIDTraits<uint16_t, 64000, 0xFFFF>）。
 *
 * 处理口径与 KI-647（Save_R3SG 的死指针清空）一致：只被段行指着的表已经没有任何
 * 车辆在跑，它的日程本来就不可恢复；把它从行里摘掉，让"这段没有自己的表"成为一个
 * 确定的状态。跟随指针摘除时一并清掉借用标记，与 Save_R3VP() 的清理同构。
 *
 * @param ol 即将销毁的订单表；nullptr 直接返回。
 */
void R3RForgetOrderList(const OrderList *ol)
{
	if (ol == nullptr) return;

	/* 段身份表：行不拥有日程，只借一个指针。 */
	for (size_t id = 1; id < _r3r_segments.size(); id++) {
		R3RSegmentRecord &rec = _r3r_segments[id];
		if (rec.orders == ol) rec.orders = nullptr;
	}

	/* 车辆上的三个挂起槽。走到这里时 orders / orders_backup / r3r_follow_orders
	 * 通常已经没有任何车辆引用（FreeChain 之前会先做交接），这里兜住
	 * r3r_pool_orders 与旧存档/旧构建留下的陈旧指针。 */
	for (Vehicle *v : Vehicle::Iterate()) {
		if (v->orders_backup == ol) v->orders_backup = nullptr;
		/* R3R (第 654 轮): 段级分配得排程若指向即将销毁的表，摘掉指针（表已不存在，
		 * 不能留下悬垂指针；正执行随之落回自有排程）。 */
		if (v->r3r_assigned_orders == ol) {
			v->r3r_assigned_orders = nullptr;
			/* 表已销毁，正执行落回自有/当前驱动表：夹一下活索引，避免沿用已释放表的坐标。 */
			if (v->r3r_follow_orders == nullptr) {
				const OrderList *const own = (v->orders != nullptr) ? v->orders : v->orders_backup;
				const uint n = (own != nullptr) ? own->GetNumOrders() : 0;
				if (n == 0 || v->cur_real_order_index >= n) v->cur_real_order_index = 0;
				if (n == 0 || v->cur_implicit_order_index >= n) v->cur_implicit_order_index = 0;
				if (n == 0 || v->cur_timetable_order_index >= n) v->cur_timetable_order_index = v->cur_real_order_index;
			}
		}
		/* R3R (第 653 轮, KI-881): 这张表若正被某车当作调度池坑位占用（跑着池表，
		 * 或耦合期间挂起在 r3r_pool_orders），销毁前先把坑位还掉，否则 issued 永久泄漏。 */
		const bool pool_holder = (v->r3r_follow_pool && v->r3r_follow_orders == ol) ||
				v->r3r_pool_orders == ol || v->r3r_pool_schedule == ol->index.base();
		if (pool_holder) (void)R3RReleaseDispatchPoolClaim(v, "forget-orderlist");
		if (v->r3r_pool_orders == ol) {
			v->r3r_pool_orders = nullptr;
			v->r3r_pool_real_index = INVALID_VEH_ORDER_ID;
			v->r3r_pool_implicit_index = INVALID_VEH_ORDER_ID;
			v->r3r_pool_timetable_index = INVALID_VEH_ORDER_ID;
			v->r3r_pool_schedule = R3R_POOL_CLAIM_NO_SCHEDULE;
			v->r3r_pool_station = R3R_POOL_CLAIM_NO_STATION;
			v->r3r_pool_yard = R3R_POOL_CLAIM_NO_YARD;
		}
		if (v->r3r_follow_orders == ol) {
			v->r3r_follow_orders = nullptr;
			v->r3r_follow_owner = VehicleID::Invalid();
			v->r3r_follow_pool = false;
			v->r3r_orders_borrowed = false;
			if (v->r3r_pool_orders == nullptr) {
				v->r3r_pool_schedule = R3R_POOL_CLAIM_NO_SCHEDULE;
				v->r3r_pool_station = R3R_POOL_CLAIM_NO_STATION;
				v->r3r_pool_yard = R3R_POOL_CLAIM_NO_YARD;
			}
		}
	}
}

/**
 * R3R（第 159 轮 / q-0=贰乙 玩家口径）：「控制段」= 命令所有者段。
 *
 * 第 159 轮把口径从**链头所在段**（P1-甲）改成**命令所有者段** —— 也就是
 * `r3r_priority` 最小的那个段头（train_cmd.cpp 的 `R3RGetPriorityHead()`）。
 * 现场样本 `INVAR-CTRL tag=couple head=48 nseg=2 ctrl=48 owner=21`：链头 48 与
 * 真正的排程主人 21 本来就是两个段，乙口径下"控制段"必须是后者 —— 链头只是
 * 承载者（carrier），它借用控制段的特质与排程，把控制段显现给玩家。
 *
 * 这里是 train_cmd.cpp 那条规则的等价复刻：读侧在最热的一段代码上（每个车节
 * 每次重绘都要认控制段），不能为它跨文件去问 owner。
 *
 * @param chain 链头（可为 nullptr）。
 * @return 控制段的段头；chain 为 nullptr 时返回 nullptr。
 */
static const Vehicle *R3RSegmentControlHead(const Vehicle *chain)
{
	if (chain == nullptr) return nullptr;

	const Vehicle *best = nullptr;
	for (const Vehicle *v = chain; v != nullptr && v->type == VehicleType::Train; v = v->Next()) {
		/* 段 = 链头本身或带 ★ 的车；每段的优先级取段头的 r3r_priority。 */
		if (v != chain && !Train::From(v)->IsSegmentFront()) continue;
		if (best == nullptr || Train::From(v)->r3r_priority < Train::From(best)->r3r_priority) best = v;
	}
	return (best != nullptr) ? best : chain;
}

/**
 * R3R (第 155 轮 / 落地清单 ③，第 159 轮改口径): the row which holds the traits
 * of the segment \a v is part of, or nullptr when those traits are read from the
 * chain head itself.
 *
 * nullptr is returned for the chain head row itself (its live fields always carry
 * the traits of the **control segment**, see below), for the **control segment**
 * (第 159 轮 / q-0=贰乙: the command-owner segment, i.e. the segment with the
 * lowest #Train::r3r_priority), recognised by both cars carrying the same
 * #Vehicle::r3r_segment_id -- and for every car whose segment has no row
 * (single segment chains, whose id is #R3R_SEGMENT_NONE, and cars of an older
 * savegame).
 *
 * 控制段的特质由**链头自身**承载（借用层）：各交接点把不再当链头的那一段自己的
 * unitnumber / name / group_id 停进自己的 *_backup（车号同时占住号池位），链头的
 * 活字段换成控制段的那一套；提交点再把停放的那一套收进链头段的行
 * （R3RBorrowControlTraits()）、把活字段收进控制段的行（R3RSyncSegmentTraits()）。
 * 于是链头一行"回退到 v->First()"读到的就是控制段的特质，字面实现"由控制段显现"。
 */
static const R3RSegmentRecord *R3RSegmentTraitRow(const Vehicle *v)
{
	const Vehicle *const head = v->First();

	/* 第 159 轮 / q-0=贰乙：链头那一行**永远**读链头的活字段。乙口径下链头是
	 * **承载者**：各交接点把链头段自己的号/名/组停进它的 *_backup、活字段换成控制段
	 * 的那一套（R3RBorrowControlTraits() 把停放的那一套收进链头段的行，
	 * R3RSyncSegmentTraits() 把活字段收进控制段的行），所以"回退到 v->First()"
	 * 读出来的正好是控制段的那一套 —— 主行由此显现控制段。
	 * 缺了这条判断时 chain->r3r_segment_id 与控制段不同，主行会读回链头段自己那一行
	 * （停放副本），显现的就成了"承载者自己的"特质。 */
	if (v == head) return nullptr;

	/* 第 159 轮 / q-0=贰乙：控制段 = 命令所有者段（不再是链头所在段）。 */
	const Vehicle *const ctrl = R3RSegmentControlHead(head);
	if (ctrl != nullptr && ctrl->r3r_segment_id == v->r3r_segment_id) return nullptr;
	return R3RSegmentGet(v->r3r_segment_id);
}

/**
 * R3R (第 627 轮续八, KI-857): 控制段的**唯一权威名称**。
 *
 * 口径（玩家 2026-12-25 拍板）：重链选名只认控制段；控制段有段行时以
 * R3RSegmentRecord::name 为唯一权威（玩家改名 CmdRenameVehicle 立即写行），
 * 没有段行的单段链才回退到该段的活名；最后回退停放副本 name_backup。
 * 空名不在这里编造：显示侧按既有规则回退「分组名 / 列车 N」（strings.cpp
 * SCC_VEHICLE_NAME）。
 *
 * Defined non-static (without a header declaration, hand-extern in train_cmd.cpp)
 * to avoid touching couple_group.h and triggering a full rebuild.
 */
std::string R3RControlSegmentAuthoritativeName(const Vehicle *chain)
{
	if (chain == nullptr) return std::string();
	const Vehicle *const head = chain->First();
	const Vehicle *const ctrl = R3RSegmentControlHead(head);
	const Vehicle *const seg = (ctrl != nullptr) ? ctrl : head;
	if (seg->r3r_segment_id != R3R_SEGMENT_NONE) {
		const R3RSegmentRecord *const row = R3RSegmentGet(seg->r3r_segment_id);
		if (row != nullptr && !row->name.empty()) return row->name;
		/* 段行存在但为空：只有该段活名 ещё未同步进段行时才用它；**不**回退
		 * name_backup（停放副本属于旧状态，会把改名/重置后的空名重新复活）。 */
		if (!seg->name.empty()) return std::string(static_cast<std::string_view>(seg->name));
		return std::string();
	}
	if (!seg->name.empty()) return std::string(static_cast<std::string_view>(seg->name));
	if (!seg->name_backup.empty()) return std::string(static_cast<std::string_view>(seg->name_backup));
	return std::string();
}

/**
 * R3R (第 627 轮续八, KI-857): 玩家改名/重置名称时，直接写控制段段行的名称。
 * 改名命令已经改了链头活名（缓存）；段行是唯一权威，重置（空串）必须清空它，
 * 不能被 R3RSegmentStoreTraits() 的 name_backup 回退重新写回旧名。
 * 单段链（无段行）无需动作：活名本身就是权威。
 */
void R3RRenameControlSegment(const Vehicle *v, const std::string &name)
{
	if (v == nullptr) return;
	const Vehicle *const head = v->First();
	const Vehicle *const ctrl = R3RSegmentControlHead(head);
	if (ctrl == nullptr || ctrl->r3r_segment_id == R3R_SEGMENT_NONE) return;
	R3RSegmentRecord *const row = R3RSegmentGet(ctrl->r3r_segment_id);
	if (row != nullptr) row->name = name;
	/* 同步控制段车的活名缓存：控制段不是链头时，改名命令只改了链头活名，
	 * 控制段自己的活名还是旧值；权威名回退/判读时不能让它复活旧名。 */
	Vehicle *const ctrl_mut = const_cast<Vehicle *>(ctrl);
	if (name.empty()) ctrl_mut->name.clear();
	else ctrl_mut->name = name;
}

UnitID R3RSegmentUnitNumber(const Vehicle *v)
{
	if (v == nullptr) return 0;

	const Vehicle *const head = v->First();
	const Vehicle *const ctrl = R3RSegmentControlHead(head);
	const bool control_view = (v == head) || (ctrl != nullptr && ctrl->r3r_segment_id == v->r3r_segment_id);
	if (control_view) {
		if (ctrl != nullptr && ctrl->r3r_segment_id != R3R_SEGMENT_NONE) {
			const R3RSegmentRecord *const crow = R3RSegmentGet(ctrl->r3r_segment_id);
			if (crow != nullptr && crow->unitnumber != 0) return crow->unitnumber;
		}
		return head->unitnumber;
	}

	const R3RSegmentRecord *const row = R3RSegmentTraitRow(v);
	if (row != nullptr && row->unitnumber != 0) return row->unitnumber;
	return head->unitnumber;
}

std::string R3RSegmentName(const Vehicle *v)
{
	if (v == nullptr) return std::string();

	/* R3R (第 627 轮续八, KI-857): 控制段视图（链头或控制段内的车）读控制段的唯一权威：
	 * 段行 → 活名 → 停放副本。单段链无段行时落回链头活名（旧行为）。 */
	const Vehicle *const head = v->First();
	const Vehicle *const ctrl = R3RSegmentControlHead(head);
	if (v == head || (ctrl != nullptr && ctrl->r3r_segment_id == v->r3r_segment_id)) {
		return R3RControlSegmentAuthoritativeName(head);
	}

	const R3RSegmentRecord *const row = R3RSegmentTraitRow(v);
	if (row != nullptr && !row->name.empty()) return row->name;

	/* 隐藏段：段行优先（唯一权威），无段行/行空才回退本车自己的名字。 */
	return std::string(static_cast<std::string_view>(v->name));
}

GroupID R3RSegmentGroupID(const Vehicle *v)
{
	if (v == nullptr) return GroupID::Invalid();

	const Vehicle *const head = v->First();
	const Vehicle *const ctrl = R3RSegmentControlHead(head);
	const bool control_view = (v == head) || (ctrl != nullptr && ctrl->r3r_segment_id == v->r3r_segment_id);
	if (control_view && ctrl != nullptr && ctrl->r3r_segment_id != R3R_SEGMENT_NONE) {
		const R3RSegmentRecord *const crow = R3RSegmentGet(ctrl->r3r_segment_id);
		if (crow != nullptr && crow->group_id != GroupID::Invalid()) {
			return (crow->group_id == GroupID::Invalid()) ? DEFAULT_GROUP : crow->group_id;
		}
		const GroupID cg = ctrl->group_id;
		return (cg == GroupID::Invalid()) ? DEFAULT_GROUP : cg;
	}

	const R3RSegmentRecord *const row = R3RSegmentTraitRow(v);
	if (row != nullptr && row->group_id != GroupID::Invalid()) return row->group_id;

	/* 第 293 轮 / KI-464：兜底必须是 DEFAULT_GROUP（未分组）而不是 Invalid。
	 * Invalid(0xFFFF) 会原样流到界面（玩家报的"列车编号跑到 65535"），而
	 * DEFAULT_GROUP(0xFFFE) 才是"这一段没有分组"的唯一合法表示。 */
	const GroupID own = head->group_id;
	return (own == GroupID::Invalid()) ? DEFAULT_GROUP : own;
}

/*
 * R3R (第 170 轮 / R170-C)：子行读的必须是**这一段自己**那一份特质。
 *
 * 上面三个访问器是"承载者视角"：链头的活字段替控制段作答（链头穿着控制段的
 * 那一套），主行靠这个显现控制段，无可替代。但子行不行 —— 当子行代表的那一段
 * 正好是**链头段自己**（乙口径下控制段 = 命令所有者段，与链头段完全可以不是
 * 同一段：车库"拖到列车前面"、耦合并入整段都是这种情况）时，"问链头"得到的
 * 又是控制段的那一套，子行就变成上一行的副本；而它的号/名其实正停在自己段的
 * 行里（R3RBorrowControlTraits() 写的）。
 *
 * 所以子行改用这一组：永远先读**本段**的行，读不到才退回本段自己的活字段 ——
 * 绝不回退到链头（链头手上是控制段的特质）。R170-C 修好了
 * R3RSegmentHiddenHeads()（把链头段自己也列出来），这三个是它的配套读侧。
 */
UnitID R3RSegmentSectionUnitNumber(const Vehicle *section)
{
	if (section == nullptr) return 0;

	const R3RSegmentRecord *const row = R3RSegmentGet(section->r3r_segment_id);
	if (row != nullptr && row->unitnumber != 0) return row->unitnumber;
	return section->unitnumber;
}

std::string R3RSegmentSectionName(const Vehicle *section)
{
	if (section == nullptr) return std::string();

	const R3RSegmentRecord *const row = R3RSegmentGet(section->r3r_segment_id);
	if (row != nullptr && !row->name.empty()) return row->name;

	/* #TinyString 空的时候存的是 nullptr，绝不能直接交给 std::string（KI-245）：
	 * 走它的 string_view 转换。 */
	return std::string(static_cast<std::string_view>(section->name));
}

GroupID R3RSegmentSectionGroupID(const Vehicle *section)
{
	if (section == nullptr) return GroupID::Invalid();

	const R3RSegmentRecord *const row = R3RSegmentGet(section->r3r_segment_id);
	if (row != nullptr && row->group_id != GroupID::Invalid()) return row->group_id;

	/* 第 293 轮 / KI-464：同 R3RSegmentGroupID()，兜底归一成 DEFAULT_GROUP。 */
	const GroupID own = section->group_id;
	return (own == GroupID::Invalid()) ? DEFAULT_GROUP : own;
}

/**
 * R3R (第 291 轮 / 修法 e): the head of the segment which holds \a v.
 *
 * Consumed by the NewGRF `parent` scope (\c newgrf_engine.cpp,
 * VehicleResolverObject ctor). The parent scope used to answer with
 * #Vehicle::First(), i.e. with the head of the whole physical chain, so every
 * parent variable read on a car of a passive set (0x42 consist cargo info,
 * 0x43 company information/livery, 0x46 motion counter, 0x47 cargo info,
 * 0x72 cargo subtype, ...) reported the **control set's** head -- and a GRF
 * which picks its spriteset from the livery it sees there repainted the passive
 * set with the active set's livery. Reading the segment head instead makes each
 * set answer for itself.
 *
 * Single-segment chains (their cars all carry #R3R_SEGMENT_NONE) and every
 * non-R3R vehicle answer with their own chain head, so their behaviour is
 * unchanged byte for byte.
 *
 * @param v Any car of a chain; nullptr is answered with nullptr.
 * @return First car of the segment containing \a v.
 */
const Vehicle *R3RSegmentHeadOf(const Vehicle *v)
{
	if (v == nullptr) return nullptr;
	if (v->type != VehicleType::Train) return v->First();
	return R3RGetCoupleGroupCarrier(Train::From(v));
}

void R3RSegmentStoreTraits(const Vehicle *v)
{
	if (v == nullptr) return;

	/* Traits are written for the control segment only: it is the one the player
	 * edits (everything the GUI offers lands on the chain head), and the one whose
	 * row is purely a mirror of the car. The other segments are collected from
	 * their cars at the commit points instead (R3RSyncSegmentTraits()).
	 *
	 * 第 159 轮 / q-0=贰乙：控制段 = **命令所有者段**，链头（玩家编辑的那辆车）
	 * 只是承载者 —— 它的活字段在提交点被换成控制段的那一套（R3RBorrowControlTraits）。
	 * 所以这里要写的是**控制段的行**：玩家在链头那一行改的号/名/组落到控制段头上，
	 * 而链头段自己的特质留在它的行里（由提交点按 parked 副本补齐），两者不再互相污染。 */
	const Vehicle *const head = v->First();
	const Vehicle *const ctrl = R3RSegmentControlHead(head);
	const uint16_t target_id = (ctrl != nullptr) ? ctrl->r3r_segment_id : head->r3r_segment_id;
	if (target_id == R3R_SEGMENT_NONE) return;

	R3RSegmentRecord *const row = R3RSegmentGet(target_id);
	if (row == nullptr) return;

	/* R3R (第 156 轮 / 落地清单 ③ 残留): write "the car's own value first, the parked
	 * copy as a fallback" instead of overwriting the whole row from the live fields.
	 * The chain head can be parked at this very moment -- a car-only consist which
	 * lent its unit number, name or group away keeps those in the *_backup fields
	 * while the live ones are zeroed. Overwriting from the live fields then erases
	 * the very traits the player just looked at, and the callers of this function
	 * (rename, set group) are exactly the ones which flush the row mid-frame. */
	row->unitnumber = (head->unitnumber != 0) ? head->unitnumber : head->unitnumber_backup;

	/* R3R (第 627 轮续八): 名称不再让 backport 覆盖控制段行 —— 借用态链头的活名
	 * 就是控制段那一套（可能为空=没有自定义名），name_backup 是链头段自己的名字，
	 * 绝不能写进控制段行。改名/重置走 R3RRenameControlSegment() 直接写行。 */
	if (!head->name.empty()) {
		row->name = head->name;
	} else if (!head->r3r_orders_borrowed && !head->name_backup.empty()) {
		row->name = head->name_backup;
	} else {
		row->name.clear();
	}

	/* 第 293 轮 / KI-464：DEFAULT_GROUP 不是有效的停放分组（见 R3RIsParkedGroupUsable）。
	 * 旧口径只排除 Invalid，于是"停成未分组"的副本会把行写成 65534，段行再被回收后
	 * 读侧就兜出 65535。活字段此时必为 DEFAULT_GROUP，直接写它即可。 */
	if (head->group_id != DEFAULT_GROUP) {
		row->group_id = head->group_id;
	} else if (R3RIsParkedGroupUsable(head->group_id_backup)) {
		row->group_id = head->group_id_backup;
	} else {
		row->group_id = DEFAULT_GROUP;
	}
}

/**
 * R3R (第 225 轮 / KI-332): copy the per-segment traits of a chain onto its clone.
 *
 * See the declaration in couple_group.h for the contract. The three traits live
 * in three places and all of them are written:
 *  - the \\*_backup fields of the segment heads (where a parked segment keeps its
 *    own value, and what R3RBorrowControlTraits() reads at the commit points --
 *    writing the row alone would be undone by the next R3RSettleChainSegments()),
 *  - the live fields of the chain head (the control segment's traits while the
 *    borrow layer is active) and of every hidden segment head (its own traits),
 *  - the row of every segment which has one.
 *
 * The loop walks both chains with GetNextVehicle() and copies car by car; the
 * segment markers were mirrored by the caller, so the two walks stay in step.
 */
void R3RCopyClonedSegmentTraits(const Train *src_chain, Train *dst_chain)
{
	if (src_chain == nullptr || dst_chain == nullptr) return;

	const Train *s = src_chain;
	Train *d = dst_chain;
	uint n = 0;
	while (s != nullptr && d != nullptr) {
		/* Parked copies first: the commit points prefer those over the live
		 * fields, so they are what makes the copy survive the next settle. */
		if (!s->name_backup.empty()) d->name_backup = s->name_backup;
		if (R3RIsParkedGroupUsable(s->group_id_backup)) d->group_id_backup = s->group_id_backup;

		/* A hidden segment head wears its own traits in the live fields. The chain
		 * head does not: it wears the control segment's ones, and its name is set
		 * by CloneVehicleName() further down the clone path. */
		if (d != dst_chain && !s->name.empty()) d->name = s->name;
		/* R3R (第 301 轮 / KI-475 P3): 分组有两本账 —— 成员字段（列表过滤读它：
		 * vehiclelist.cpp 的 GroupIsInGroup(R3RSegmentGroupID(v), group)）与
		 * num_vehicle 统计量（组树计数读它：group_cmd.cpp 的 GetGroupNumVehicle）。
		 * 建车时 GroupStatistics::CountVehicle(v, +1) 把车记进 DEFAULT_GROUP（此刻还
		 * 没分组），而**唯一**的搬家动作是 AddVehicleToGroup() 里那对 -1/+1；
		 * SetTrainGroupID()/R3RSetSegmentGroupID() 只维护 num_engines。
		 * 这里原来是裸赋值 ⇒ 克隆品"成员字段进了组 3、未分组的计数却没减"，组树
		 * 说它还在未分组、列表按 group_id 过滤又不显示（玩家报的 P3-a/P3-b/P3-c
		 * 三个现象其实是同一个 bug）。只有链头参与 num_vehicle 簿记，故只对链头
		 * 做一次配对搬迁；from == to 时净零，不动统计。 */
		if (d == dst_chain && d->IsPrimaryVehicle() && d->group_id != s->group_id) {
			const GroupID from = d->group_id;
			GroupStatistics::CountVehicle(d, -1);
			d->group_id = s->group_id;
			GroupStatistics::CountVehicle(d, 1);
		} else {
			d->group_id = s->group_id;
		}

		if (d == dst_chain || d->IsSegmentFront()) {
			/* Only a segment head carries the group mask and the priority. */
			d->couple_groups = R3RGetCoupleGroupsOfSegment(s);
			d->r3r_priority = s->r3r_priority;

			/* R3R (第 227 轮 / KI-334): the segment's own schedule must travel
			 * with the clone as well. The chain head's *live* orders are handled
			 * by CmdCloneOrder() (CO_COPY / CO_SHARE, see order_cmd.cpp), but that
			 * only covers the head -- and a chain head in the borrow layer drives
			 * the control segment's schedule, not its own. The schedule a segment
			 * head keeps for itself lives in the parked copy (orders_backup), which
			 * is exactly how a hidden segment (depot drag / couple borrow) carries
			 * its own orders. Without copying it, dragging that hidden segment out
			 * of the clone yields an empty order list (the reported bug).
			 *
			 * Deep-copy the list: the clone must own its orders, sharing the
			 * pointer would leave two independent trains on one OrderList and
			 * reproduce the dangling-list crash (KI-93). */
			const OrderList *src_own = nullptr;
			VehicleOrderID src_real = INVALID_VEH_ORDER_ID;
			VehicleOrderID src_impl = INVALID_VEH_ORDER_ID;
			if (s->orders_backup != nullptr) {
				src_own = s->orders_backup;
				src_real = s->orders_backup_real_index;
				src_impl = s->orders_backup_implicit_index;
			} else if (d != dst_chain && s->orders != nullptr &&
					(!s->r3r_orders_borrowed || s->IsR3RFollower())) {
				/* A hidden segment which still holds its own orders in the live
				 * field (never parked). The chain head is deliberately excluded:
				 * its live orders are taken care of by CmdCloneOrder().
				 * KI-465 修法 D: a segment following somebody else's schedule keeps
				 * its own list in `orders`, so only the legacy borrow layout (table
				 * swapped into `orders`, no follow pointer) must be skipped here. */
				src_own = s->orders;
				src_real = s->cur_real_order_index;
				src_impl = s->cur_implicit_order_index;
			}
			if (src_own != nullptr && src_own->GetNumOrders() > 0) {
				std::vector<Order> orders;
				orders.reserve(src_own->GetNumOrders());
				for (const Order *order : src_own->Orders()) {
					orders.emplace_back(*order);
					TraceRestrictRemoveNonOwnedReferencesFromOrder(&orders.back(), d->owner);
				}
				/* A freshly cloned car never carries a parked schedule yet. */
				assert(d->orders_backup == nullptr);
				assert(OrderList::CanAllocateItem());
				d->orders_backup = OrderList::Create(std::move(orders), d);
				d->orders_backup->GetScheduledDispatchScheduleSet() = src_own->GetScheduledDispatchScheduleSet();
				for (DispatchSchedule &ds : d->orders_backup->GetScheduledDispatchScheduleSet()) {
					ds.ResetStateAfterClone();
				}
				d->orders_backup_real_index = src_real;
				d->orders_backup_implicit_index = src_impl;
				/* The clone's own schedule now sits in the parked copy, so the live
				 * field is not its own -- the same state R3RReturnBorrowedOrders()
				 * expects when the segment head becomes a chain head again. */
				d->r3r_orders_borrowed = true;

				/* Read-only probe: ORD-IDX-WATCH only watches the live orders, so a
				 * hidden segment whose schedule sits in orders_backup would be
				 * invisible there. One line per copied segment head makes the
				 * round-227 fix verifiable (n must equal the source segment). */
				
			}

			/* The row is the formal home of a hidden segment's traits; the control
			 * segment's row is mirrored from the live fields by R3RSegmentStoreTraits(). */
			const std::string name = R3RSegmentSectionName(s);
			GroupID group = R3RSegmentSectionGroupID(s);
			if (group == DEFAULT_GROUP) group = GroupID::Invalid();

			R3RSegmentRecord *const row = R3RSegmentGet(d->r3r_segment_id);
			if (row != nullptr) {
				if (!name.empty()) row->name = name;
				if (group != GroupID::Invalid()) row->group_id = group;
			}
		}

		++n;
		s = s->GetNextVehicle();
		d = d->GetNextVehicle();
	}
}

/**
 * R3R (第 156 轮 / 落地清单 ⑦): reconcile the segment table with the live cars.
 *
 * Segment rows carry the R3R segment traits and are rewritten at every commit point
 * (R3RSyncSegmentTraits() / R3RSyncHiddenSegmentTraits()), yet three situations can
 * leave "a row without a car" or "a car with an empty row" behind:
 *  - the R3SG chunk restores rows verbatim, so a savegame written between two commit
 *    points can carry rows whose car is long gone;
 *  - a downgrade / merge path which missed its R3RSegmentFree() leaks such a row;
 *  - rows written by a build predating the "fall back to the live fields" rule can be
 *    completely empty.
 *
 * Two deliberately conservative actions:
 *  - a row no car claims is freed, but only when it is entirely empty (no order list
 *    pointer, no number, no name, no group): anything else may still be a live borrow
 *    and is left alone;
 *  - a claimed row whose three traits are all empty is rebuilt from its segment head,
 *    preferring the parked copies (a segment which lent its traits away keeps them in
 *    the *_backup fields) -- the same value rule R3RSyncHiddenSegmentTraits() uses.
 *
 * No order list pointer, car field or chain order is touched, so this is safe to run
 * while the map is already live.
 *
 * @param tag Short tag for the debug log.
 */
static void R3RSegmentReconcileRows(const char *tag)
{
	/* Which segments are still claimed, and by which car -- their head (the ★ car, or
	 * for the first segment the chain head). Every car of a segment shares its ID, so
	 * the head is the car which opens it in chain order. */
	std::vector<const Train *> claimed(R3RSegmentPoolSize(), nullptr);

	for (const Vehicle *v : Vehicle::Iterate()) {
		if (v->type != VehicleType::Train) continue;
		const Train *const t = Train::From(v);
		const uint16_t id = t->r3r_segment_id;
		if (id == R3R_SEGMENT_NONE || id > R3R_SEGMENT_ID_MAX || id >= claimed.size()) continue;

		const Vehicle *const prev = t->Previous();
		const bool seg_front = t->IsSegmentFront() || prev == nullptr || prev->r3r_segment_id != id;
		if (seg_front && (claimed[id] == nullptr || !claimed[id]->IsSegmentFront())) claimed[id] = t;
	}

	uint orphan = 0;
	uint rebuilt = 0;

	for (size_t id = 1; id < claimed.size(); id++) {
		R3RSegmentRecord *const row = R3RSegmentGet(static_cast<uint16_t>(id));
		if (row == nullptr) continue;

		const Train *const head = claimed[id];
		if (head == nullptr) {
			if (row->orders != nullptr || row->unitnumber != 0 || !row->name.empty() ||
					row->group_id != GroupID::Invalid()) {
				continue;	// Still carries something: possibly a live borrow.
			}
			R3RSegmentFree(static_cast<uint16_t>(id));
			orphan++;
			continue;
		}

		if (row->unitnumber != 0 || !row->name.empty() || row->group_id != GroupID::Invalid()) continue;

		/* R3R (第 159 轮 / q-0=贰乙): a chain head which is currently the borrower
		 * of another segment's traits (r3r_orders_borrowed) carries the **control**
		 * segment's unitnumber / name / group_id in its live fields, so those must
		 * never be copied in as this segment's own values -- only the parked copies
		 * count. (A section head which is not the chain head never borrows.) */
		const bool borrowed = head->r3r_orders_borrowed;
		if (head->unitnumber_backup != 0) {
			row->unitnumber = head->unitnumber_backup;
		} else if (!borrowed) {
			row->unitnumber = head->unitnumber;
		}
		if (!head->name_backup.empty()) {
			row->name = head->name_backup;
		} else if (!borrowed) {
			row->name = head->name;
		}
		/* 第 293 轮 / KI-464：DEFAULT_GROUP 副本不是该段自己的分组，不能当成行值写回。 */
		if (R3RIsParkedGroupUsable(head->group_id_backup)) {
			row->group_id = head->group_id_backup;
		} else if (!borrowed) {
			row->group_id = (head->group_id == GroupID::Invalid()) ? DEFAULT_GROUP : head->group_id;
		}
		rebuilt++;
	}

	if (orphan == 0 && rebuilt == 0) return;
}

std::vector<const Vehicle *> R3RSegmentHiddenHeads(const Vehicle *chain)
{
	std::vector<const Vehicle *> heads;
	if (chain == nullptr) return heads;

	/* A segment starts at a car which carries #VehicleRailFlag::SegmentFront (★);
	 * the leading segment starts at the chain head and is skipped by starting the
	 * walk at the second car. Articulated parts belong to their parent's section
	 * and are never section heads, so they are passed over here as well.
	 *
	 * 第 159 轮 / q-0=贰乙：子行列出的是"非控制段"，而控制段 = 命令所有者段。
	 * 于是控制段那一段不再列子行 —— 它的特质已经由链头那一行显现。
	 *
	 * 第 170 轮 / R170-C：链头段自己也要列出来（只要它不是控制段）。乙口径下控制段
	 * 与链头段完全可以不是同一段（车库"拖到列车前面"、耦合并入整段都是），这时链头
	 * 那一行显现的是**控制段**的特质，而链头段自己的号/名只停在自己的行里 —— 不给它
	 * 子行，玩家在车队列表里就看不到这一段（现场 R170-C：车库拖动耦合出来的那一段
	 * 没有子行）。承载者仍用链头本身：段 ID 放在 r3r_hidden_section，绘制子行时走
	 * R3RSegmentSection*() 读本段的行，不会读成链头手上的控制段特质。 */
	const Vehicle *const ctrl = R3RSegmentControlHead(chain);
	if (ctrl != nullptr && ctrl->r3r_segment_id != chain->r3r_segment_id) heads.push_back(chain);
	for (const Vehicle *v = chain->Next(); v != nullptr && v->type == VehicleType::Train; v = v->Next()) {
		if (v->IsArticulatedPart()) continue;
		if (ctrl != nullptr && v == ctrl) continue;
		if (Train::From(v)->IsSegmentFront()) heads.push_back(v);
	}
	return heads;
}
