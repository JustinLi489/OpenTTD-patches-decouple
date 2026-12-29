/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file order_cmd.cpp Handling of orders. */

#include "stdafx.h"
#include "debug.h"
#include "command_func.h"
#include "company_func.h"
#include "news_func.h"
#include "strings_func.h"
#include "timetable.h"
#include "station_base.h"
#include "station_map.h"
#include "station_func.h"
#include "map_func.h"
#include "cargotype.h"
#include "vehicle_func.h"
#include "depot_base.h"
#include "core/bitmath_func.hpp"
#include "core/container_func.hpp"
#include "core/pool_func.hpp"
#include "aircraft.h"
#include "roadveh.h"
#include "station_base.h"
#include "waypoint_base.h"
#include "company_base.h"
#include "infrastructure_func.h"
#include "order_backup.h"
#include "order_bulk.h"
#include "order_cmd.h"
#include "cheat_type.h"
#include "viewport_func.h"
#include "order_dest_func.h"
#include "vehiclelist.h"
#include "tracerestrict.h"
#include "train.h"
#include "couple_group.h"

#include "date_func.h"
#include "schdispatch.h"

#include "timetable_cmd.h"
#include "train_cmd.h"
#include "train.h"

#include "table/strings.h"

#include <limits>
#include <ranges>
#include <utility>
#include <vector>

#include "safeguards.h"


/* DestinationID must be at least as large as every these below, because it can
 * be any of them
 */
static_assert(sizeof(DestinationID) >= sizeof(DepotID));
static_assert(sizeof(DestinationID) >= sizeof(StationID));
static_assert(sizeof(DestinationID) >= sizeof(TraceRestrictSlotID));

/* OrderTypeMask must be large enough for all order types */
static_assert(std::numeric_limits<OrderTypeMask>::digits >= OT_END);

OrderPool _order_pool("Order");
INSTANTIATE_POOL_METHODS(Order)
OrderListPool _orderlist_pool("OrderList");
INSTANTIATE_POOL_METHODS(OrderList)

btree::btree_map<uint32_t, uint32_t> _order_destination_refcount_map;
bool _order_destination_refcount_map_valid = false;

enum class CmdInsertOrderIntlFlag : uint8_t {
	AllowLoadByCargoType,   ///< Allow load by cargo type
	AllowDuplicateUnbunch,  ///< Allow duplicate unbunch orders
	NoUnbunchChecks,        ///< Do not perform unbunch checks
	NoConditionTargetCheck, ///< Do not check target of conditional jump orders
};
using CmdInsertOrderIntlFlags = EnumBitSet<CmdInsertOrderIntlFlag, uint8_t>;

static CommandCost CmdInsertOrderIntl(DoCommandFlags flags, Vehicle *v, VehicleOrderID sel_ord, const Order &new_order, CmdInsertOrderIntlFlags insert_flags);

void IntialiseOrderDestinationRefcountMap()
{
	ClearOrderDestinationRefcountMap();
	/* R3R (第 536 轮, KI-721): 按**表**重建，而不是按"车辆实际在跑的表"。
	 *
	 * 增量侧（RegisterOrderDestination / UnregisterOrderDestination）永远拿
	 * OrderList::GetFirstSharedVehicle() 的 owner/type 作键、每张表只登记一次，
	 * 所以重建必须用同一口径。原先按车辆遍历（v->Orders() 会走 GetEffectiveOrders()）
	 * 有两个方向相反的偏差：
	 *  - 跟随者（r3r_follow_orders，KI-465 修法 D）与它的主人各数同一张表一遍
	 *    ⇒ 重建 > 增量；
	 *  - 停在 Vehicle::orders_backup 里的停放表（由 OrderList::Create(..., v) 的
	 *    Initialize(v) 登记过）与只被段身份表指着的表，重建都数不到 ⇒ 增量 > 重建。
	 * 两种都会让 CheckCaches 在每次 desync 报告里喊
	 * "Order destination refcount map mismatch"，把真正的诊断信息埋掉
	 * （2026-11-28 的三份服务端日志两端全中）。
	 *
	 * 无主排程（Initialize(nullptr)：first_shared == nullptr）从未登记过，跳过。 */
	for (const OrderList *ol : OrderList::Iterate()) {
		const Vehicle *const first_shared = ol->GetFirstSharedVehicle();
		if (first_shared == nullptr) continue;
		for (const Order *order : ol->Orders()) {
			if (order->IsType(OT_GOTO_STATION) || order->IsType(OT_GOTO_WAYPOINT) || order->IsType(OT_IMPLICIT)) {
				_order_destination_refcount_map[OrderDestinationRefcountMapKey(order->GetDestination().ToStationID(), first_shared->owner, order->GetType(), first_shared->type)]++;
			}
		}
	}
	_order_destination_refcount_map_valid = true;
}

void ClearOrderDestinationRefcountMap()
{
	_order_destination_refcount_map.clear();
	_order_destination_refcount_map_valid = false;
}

void UpdateOrderDestinationRefcount(const Order *order, VehicleType type, Owner owner, int delta)
{
	if (order->IsType(OT_GOTO_STATION) || order->IsType(OT_GOTO_WAYPOINT) || order->IsType(OT_IMPLICIT)) {
		_order_destination_refcount_map[OrderDestinationRefcountMapKey(order->GetDestination().ToStationID(), owner, order->GetType(), type)] += delta;
	}
}

void Order::InvalidateGuiOnRemove()
{
	/* We can visit oil rigs and buoys that are not our own. They will be shown in
	 * the list of stations. So, we need to invalidate that window if needed. */
	if (this->IsType(OT_GOTO_STATION) || this->IsType(OT_GOTO_WAYPOINT)) {
		BaseStation *bs = BaseStation::GetIfValid(this->GetDestination().ToStationID());
		if (bs != nullptr && bs->owner == OWNER_NONE) InvalidateWindowClassesData(WindowClass::StationList);
	}
}

/**
 * 'Free' the order
 * @note ONLY use on "current_order" vehicle orders!
 */
void Order::Free()
{
	this->type  = OT_NOTHING;
	this->flags = 0;
	this->dest  = 0;
	DeAllocExtraInfo();
}

/**
 * Makes this order a Go To Station order.
 * @param destination the station to go to.
 */
void Order::MakeGoToStation(StationID destination)
{
	this->type = OT_GOTO_STATION;
	this->flags = 0;
	this->dest = destination;
}

/**
 * Makes this order a Go To Depot order.
 * @param destination   the depot to go to.
 * @param order         is this order a 'default' order, or an overridden vehicle order?
 * @param non_stop_type how to get to the depot?
 * @param action        what to do in the depot?
 * @param cargo         the cargo type to change to.
 */
void Order::MakeGoToDepot(DestinationID destination, OrderDepotTypeFlags order, OrderNonStopFlags non_stop_type, OrderDepotActionFlags action, CargoType cargo)
{
	this->type = OT_GOTO_DEPOT;
	this->SetDepotOrderType(order);
	this->SetDepotActionType(action);
	this->SetNonStopType(non_stop_type);
	this->dest = destination;
	this->SetRefit(cargo);
}

/**
 * Makes this order a Go To Waypoint order.
 * @param destination the waypoint to go to.
 */
void Order::MakeGoToWaypoint(StationID destination)
{
	this->type = OT_GOTO_WAYPOINT;
	this->flags = 0;
	this->dest = destination;
}

/**
 * Makes this order a Loading order.
 * @param ordered is this an ordered stop?
 */
void Order::MakeLoading(bool ordered)
{
	this->type = OT_LOADING;
	if (!ordered) this->flags = 0;
}

/**
 * Update the jump counter, for percent probability
 * conditional orders
 *
 * Not that jump_counter is signed and may become
 * negative when a jump has been taken
 *
 * @param percent the jump chance in %.
 * @param dry_run whether this is a dry-run, so do not execute side-effects
 *
 * @return true if the jump should be taken
 */
bool Order::UpdateJumpCounter(uint8_t percent, bool dry_run)
{
	const int8_t jump_counter = this->GetJumpCounter();
	if (dry_run) return jump_counter >= 0;
	if (jump_counter >= 0) {
		this->SetJumpCounter(jump_counter + (percent - 100));
		return true;
	}
	this->SetJumpCounter(jump_counter + percent);
	return false;
}

/**
 * Makes this order a Leave Station order.
 */
void Order::MakeLeaveStation()
{
	this->type = OT_LEAVESTATION;
	this->flags = 0;
}

/**
 * Makes this order a Dummy order.
 */
void Order::MakeDummy()
{
	this->type = OT_DUMMY;
	this->flags = 0;
}

/**
 * Makes this order an conditional order.
 * @param order the order to jump to.
 */
void Order::MakeConditional(VehicleOrderID order)
{
	this->type = OT_CONDITIONAL;
	this->flags = order;
	this->dest = 0;
}

/**
 * Makes this order an implicit order.
 * @param destination the station to go to.
 */
void Order::MakeImplicit(StationID destination)
{
	this->type = OT_IMPLICIT;
	this->dest = destination;
}

void Order::MakeWaiting()
{
	const bool wait_timetabled = this->IsWaitTimetabled();
	this->type = OT_WAITING;
	this->SetWaitTimetabled(wait_timetabled);
}

void Order::MakeLoadingAdvance(StationID destination)
{
	this->type = OT_LOADING_ADVANCE;
	this->dest = destination;
}

void Order::MakeReleaseSlot()
{
	this->type = OT_SLOT;
	this->dest = INVALID_TRACE_RESTRICT_SLOT_ID;
	this->flags = OSST_RELEASE;
}

void Order::MakeTryAcquireSlot()
{
	this->type = OT_SLOT;
	this->dest = INVALID_TRACE_RESTRICT_SLOT_ID;
	this->flags = OSST_TRY_ACQUIRE;
}

void Order::MakeReleaseSlotGroup()
{
	this->type = OT_SLOT_GROUP;
	this->dest = INVALID_TRACE_RESTRICT_SLOT_ID;
	this->flags = OSGST_RELEASE;
}

void Order::MakeChangeCounter()
{
	this->type = OT_COUNTER;
	this->dest = INVALID_TRACE_RESTRICT_COUNTER_ID;
	this->flags = 0;
}

void Order::MakeLabel(OrderLabelSubType subtype)
{
	this->type = OT_LABEL;
	this->flags = subtype;
}

void Order::MakeDecouple(OrderDecoupleFlags decouple, uint8_t num_decouple)
{
	this->SetType(OT_DECOUPLE);
	this->flags = 0;
	this->SetDecouple(decouple);
	this->SetNumDecouple(num_decouple);
}

void Order::MakeGoToCouple(DestinationID dest, OrderCoupleLoadFlags load, CargoType cargo, bool depot_target)
{
	this->SetType(OT_GOTO_COUPLE);
	this->flags = 0;
	this->dest = dest;
	this->SetCoupleLoad(load);
	this->SetCoupleCargoType(cargo);
	this->SetCoupleIsDepot(depot_target);
}

void Order::MakeWaitCouple()
{
	this->SetType(OT_WAIT_COUPLE);
	this->flags = 0;
}

void Order::MakeCoupleEnd()
{
	this->SetType(OT_COUPLE_END);
	this->flags = 0;
}

/**
 * R3R (KI-302): convert the order type of this order from the old 5 bit encoding
 * (OT_GOTO_COUPLE = 0x10, OT_WAIT_COUPLE = 0x11) to the current encoding.
 *
 * Before KI-302 Order::GetType() read bits 0..4, so the R3R order types were
 * stored with bit 4 set. Under the current encoding those bytes mean OT_NOTHING
 * and "OT_GOTO_STATION with a middle stop location" respectively.
 *
 * Saves written by builds which carry XSLFI_R3R_ORDER_TYPE_ENC already use the
 * current encoding and are left untouched, as a 0x11 byte there is a legitimate
 * station order.
 *
 * @param old_encoding whether this order was read from a savegame which used the
 * old 5 bit order type encoding.
 */
void Order::R3RMigrateOldTypeEncoding(bool old_encoding)
{
	/* R3R (round 647): the old 5-bit encoding left raw bytes 0x10 (OT_GOTO_COUPLE)
	 * and 0x11 (OT_WAIT_COUPLE) in saves. The new encoding stores those types as
	 * base OT_DECOUPLE (0x0F) plus the sub-type in bits 4..5, so 0x10 decodes as
	 * OT_NOTHING (low nibble 0) and is not displayable -- DrawOrderString() hits
	 * NOT_REACHED. Byte 0x10 can never be produced by the new encoding, so repair
	 * it unconditionally (also covers saves re-saved by builds which failed to
	 * migrate the ORDL order_vector). Byte 0x11 is ambiguous with a station order
	 * stopping in the middle of the platform; only migrate it when it carries no
	 * destination and no flags (the exact shape MakeWaitCouple() wrote), or on the
	 * old encoding unconditionally (as before). */
	if (this->type == 0x10) {
		this->SetType(OT_GOTO_COUPLE);
		return;
	}
	if (this->type == 0x11 && this->dest.base() == 0 && (old_encoding || this->flags == 0)) {
		this->SetType(OT_WAIT_COUPLE);
	}
}

/**
 * Make this depot/station order also a refit order.
 * @param cargo   the cargo type to change to.
 * @pre IsType(OT_GOTO_DEPOT) || IsType(OT_GOTO_STATION).
 */
void Order::SetRefit(CargoType cargo)
{
	this->refit_cargo = cargo;
}

/**
 * Does this order have the same type, flags and destination?
 * @param other the second order to compare to.
 * @return true if the type, flags and destination match.
 */
bool Order::Equals(const Order &other) const
{
	/* In case of go to nearest depot orders we need "only" compare the flags
	 * with the other and not the nearest depot order bit or the actual
	 * destination because those get clear/filled in during the order
	 * evaluation. If we do not do this the order will continuously be seen as
	 * a different order and it will try to find a "nearest depot" every tick. */
	if ((this->IsType(OT_GOTO_DEPOT) && this->type == other.type) &&
			((this->GetDepotActionType() & ODATFB_NEAREST_DEPOT) != 0 ||
			 (other.GetDepotActionType() & ODATFB_NEAREST_DEPOT) != 0)) {
		return this->GetDepotOrderType() == other.GetDepotOrderType() &&
				(this->GetDepotActionType() & ~ODATFB_NEAREST_DEPOT) == (other.GetDepotActionType() & ~ODATFB_NEAREST_DEPOT);
	}

	return this->type == other.type && this->flags == other.flags && this->dest == other.dest;
}

/**
 * Is this order derived from another order.
 * @param other the second order to compare to.
 * @return true the order is derived from the other order.
 */
bool Order::IsDerivedFrom(const Order &other) const
{
	if (this->IsAnyLoadingType() || this->IsType(OT_GOTO_STATION)) {
		return other.IsType(OT_GOTO_STATION) && this->dest == other.dest;
	}

	return this->Equals(other);
}

/**
 * Pack this order into a 16 bits integer as close to the TTD
 * representation as possible.
 * @return the TTD-like packed representation.
 */
uint16_t Order::MapOldOrder() const
{
	uint16_t order = this->GetType();
	switch (this->GetType()) {
		case OT_GOTO_STATION:
			if (this->GetUnloadType() == OrderUnloadType::Unload) SetBit(order, 5);
			if (this->IsFullLoadOrder()) SetBit(order, 6);
			if (this->GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) SetBit(order, 7);
			order |= GB(this->GetDestination().value, 0, 8) << 8;
			break;
		case OT_GOTO_DEPOT:
			if (!this->GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) SetBit(order, 6);
			SetBit(order, 7);
			order |= GB(this->GetDestination().value, 0, 8) << 8;
			break;
		case OT_LOADING:
			if (this->IsFullLoadOrder()) SetBit(order, 6);
			/* If both "no load" and "no unload" are set, return nothing order instead */
			if ((this->GetLoadType() == OrderLoadType::NoLoad) && (this->GetUnloadType() == OrderUnloadType::NoUnload)) {
				order = OT_NOTHING;
			}
			break;
		default:
			break;
	}
	return order;
}

/**
 * Updates the widgets of a vehicle which contains the order-data
 * @param v The vehicle to update the widgets for.
 * @param data The arbitrary data to send to the widgets.
 */
void InvalidateVehicleOrder(const Vehicle *v, int data)
{
	InvalidateWindowData(WindowClass::VehicleView, v->index);
	SetWindowDirty(WindowClass::ScheduledDispatchSlots, v->index);

	if (data != 0) {
		/* Calls SetDirty() too */
		InvalidateWindowData(WindowClass::VehicleOrders, v->index, data);
		InvalidateWindowData(WindowClass::VehicleTimetable, v->index, data);
		return;
	}

	SetWindowDirty(WindowClass::VehicleOrders, v->index);
	SetWindowDirty(WindowClass::VehicleTimetable, v->index);
}

/**
 *
 * Updates the widgets of a vehicle which contains the order-data
 *
 */
void InvalidateVehicleOrderOnMove(const Vehicle *v, VehicleOrderID from, VehicleOrderID to, uint16_t count)
{
	SetWindowDirty(WindowClass::VehicleView, v->index);
	SetWindowDirty(WindowClass::ScheduledDispatchSlots, v->index);

	extern void InvalidateOrderListWindowOnOrderMove(VehicleID veh, VehicleOrderID from, VehicleOrderID to, uint16_t count);
	extern void InvalidateTimetableListWindowOnOrderMove(VehicleID veh, VehicleOrderID from, VehicleOrderID to, uint16_t count);
	InvalidateOrderListWindowOnOrderMove(v->index, from, to, count);
	InvalidateTimetableListWindowOnOrderMove(v->index, from, to, count);
}

const char *Order::GetLabelText() const
{
	assert(this->IsType(OT_LABEL) && this->GetLabelSubType() == OLST_TEXT);
	if (this->extra == nullptr) return "";
	const char *text = (const char *)(this->extra->cargo_type_flags);
	if (ttd_strnlen(text, lengthof(this->extra->cargo_type_flags)) == lengthof(this->extra->cargo_type_flags)) {
		/* Not null terminated, give up */
		return "";
	}
	return text;
}

void Order::SetLabelText(std::string_view text)
{
	assert(this->IsType(OT_LABEL) && this->GetLabelSubType() == OLST_TEXT);
	this->CheckExtraInfoAlloced();
	strecpy(std::span((char *)(this->extra->cargo_type_flags), lengthof(this->extra->cargo_type_flags)), text);
}

/**
 *
 * Assign data to an order (from another order)
 *   This function makes sure that the index is maintained correctly
 * @param other the data to copy (except next pointer).
 *
 */
void Order::AssignOrder(const Order &other)
{
	this->type  = other.type;
	this->flags = other.flags;
	this->dest  = other.dest;

	this->refit_cargo   = other.refit_cargo;

	this->wait_time   = other.wait_time;

	this->travel_time = other.travel_time;
	this->max_speed   = other.max_speed;

	this->occupancy = other.occupancy;

	if (other.extra != nullptr && (this->GetUnloadType() == OrderUnloadType::CargoTypeUnload || this->GetLoadType() == OrderLoadType::CargoTypeLoad
			|| (this->IsType(OT_LABEL) && this->GetLabelSubType() == OLST_TEXT)
			|| other.extra->xdata != 0 || other.extra->xdata2 != 0 || other.extra->xflags != 0 || other.extra->dispatch_index != 0 || other.extra->colour != 0)) {
		this->AllocExtraInfo();
		*(this->extra) = *(other.extra);
	} else {
		this->DeAllocExtraInfo();
	}
}

void Order::AllocExtraInfo()
{
	if (!this->extra) {
		this->extra.reset(new OrderExtraInfo());
	}
}

void Order::DeAllocExtraInfo()
{
	this->extra.reset();
}

void CargoStationIDVectorSet::FillNextStoppingStation(const Vehicle *v, const OrderList *o, const Order *first, uint hops)
{
	this->more.clear();
	this->first = o->GetNextStoppingStation(v, ALL_CARGOTYPES, first, hops);
	if (this->first.cargo_mask != ALL_CARGOTYPES) {
		CargoTypes have_cargoes = this->first.cargo_mask;
		do {
			this->more.push_back(o->GetNextStoppingStation(v, ~have_cargoes, first, hops));
			have_cargoes |= this->more.back().cargo_mask;
		} while (have_cargoes != ALL_CARGOTYPES);
	}
}

void OrderList::CopyOrderListContents(const OrderList &other)
{
	this->orders = other.orders;
	this->route_overlay_colour = other.route_overlay_colour;
	this->num_manual_orders = other.num_manual_orders;
	this->num_vehicles = other.num_vehicles;
	this->first_shared = other.first_shared;
	this->timetable_duration = other.timetable_duration;
	this->total_duration = other.total_duration;
	this->dispatch_schedules = other.dispatch_schedules;
}

/**
 * Recomputes everything.
 * @param v one of vehicle that is using this orderlist, or nullptr for an ownerless
 *          ("loose") schedule which lives in the schedule pool on its own.
 *
 * R3R (第 417 轮 无主排程): an ownerless list keeps `first_shared == nullptr` and
 * `num_vehicles == 0`. It has never been registered in any destination reference
 * list, so the counters are recomputed from the orders alone and nothing is
 * registered here; as soon as a vehicle adopts the list (AssignR3RSchedule) the
 * normal path below registers everything for it.
 */
void OrderList::Initialize(Vehicle *v)
{
	this->first_shared = v;

	this->num_manual_orders = 0;
	this->num_vehicles = (v != nullptr) ? 1 : 0;
	this->timetable_duration = 0;
	this->total_duration = 0;

	if (v == nullptr) {
		for (const Order *o : this->Orders()) {
			if (!o->IsType(OT_IMPLICIT)) ++this->num_manual_orders;
			if (!o->IsType(OT_CONDITIONAL)) {
				this->timetable_duration += o->GetTimetabledWait() + o->GetTimetabledTravel();
				this->total_duration += o->GetWaitTime() + o->GetTravelTime();
			}
		}
		return;
	}

	VehicleType type = v->type;
	Owner owner = v->owner;

	for (const Order *o : this->Orders()) {
		if (!o->IsType(OT_IMPLICIT)) ++this->num_manual_orders;
		if (!o->IsType(OT_CONDITIONAL)) {
			this->timetable_duration += o->GetTimetabledWait() + o->GetTimetabledTravel();
			this->total_duration += o->GetWaitTime() + o->GetTravelTime();
		}
		RegisterOrderDestination(o, type, owner);
	}

	for (Vehicle *u = this->first_shared->PreviousShared(); u != nullptr; u = u->PreviousShared()) {
		++this->num_vehicles;
		this->first_shared = u;
	}

	for (const Vehicle *u = v->NextShared(); u != nullptr; u = u->NextShared()) ++this->num_vehicles;
}

/**
 * Recomputes Timetable duration.
 * Split out into a separate function so it can be used by afterload.
 */
void OrderList::RecalculateTimetableDuration()
{
	this->timetable_duration = 0;
	for (const Order *o : this->Orders()) {
		if (!o->IsType(OT_CONDITIONAL)) {
			this->timetable_duration += o->GetTimetabledWait() + o->GetTimetabledTravel();
		}
	}
}

/**
 * R3R (couple priority, route A): a "borrow" makes the consist's chain head and its
 * command owner point at the *same* OrderList without registering it as a shared order
 * list, so OrderList::num_vehicles counts only one of them. Every place which reasons
 * "IsShared() == false, so this list is mine to destroy" is therefore wrong for such a
 * list: the other referrer would be left with a dangling orders pointer, and the next
 * time it is touched it reads freed memory. That is the reported crash
 * crash-20260917T130637Z.log: CmdDepotSellAllVehicles -> CmdSellRailWagon ->
 * delete sell_head -> Vehicle::PreDestructor -> DeleteVehicleOrders, where
 * IsOrderListShared() read the freed list (0xDDDD.. debug heap poison) as "shared" and
 * RemoveFromShared()/FirstShared() then dereferenced that poison.
 *
 * Find a live vehicle which still refers to the given order list, ignoring one vehicle
 * (the one which is currently letting go of the list).
 * @param ol The order list.
 * @param except Vehicle to ignore, may be nullptr.
 * @return A live vehicle still using the list, or nullptr.
 */
static Vehicle *R3RFindOrderListReferrer(const OrderList *ol, const Vehicle *except)
{
	Vehicle *follower = nullptr;
	for (Vehicle *w : Vehicle::Iterate()) {
		if (w == except) continue;
		if (except != nullptr && w->type != except->type) continue;
		/* A real owner always wins: for it `orders`/`orders_backup` point at the list. */
		if (w->orders == ol || w->orders_backup == ol) return w;
		/* R3R (KI-465 修法 D): a follower references the list it runs through the
		 * follow pointer, not through `orders` (which stays on its own list). Only
		 * used when nobody owns the list any more -- see OrderList::FreeChain(). */
		if (follower == nullptr && w->r3r_follow_orders == ol) follower = w;
	}
	return follower;
}

/**
 * R3R (第 536 轮, KI-720): 一张订单表即将被销毁时，摘掉所有指向它的 R3R 侧引用。
 *
 * 定义在 src\couple_group.cpp —— 段身份表 `_r3r_segments` 在那里。这里只做前置声明
 * 而不写进头文件：唯一的调用点就是下面的 OrderList::FreeChain()，而改 `src\*.h`
 * 会强制一次全量重编。
 *
 * @param ol 即将销毁的订单表；nullptr 直接返回。
 */
void R3RForgetOrderList(const OrderList *ol);

/**
 * Free a complete order chain.
 * @param keep_orderlist If this is true only delete the orders, otherwise also delete the OrderList.
 * @note do not use on "current_order" vehicle orders!
 * @note R3R: callers must detach their own pointer (orders/orders_backup) *before* calling
 *       this with keep_orderlist == false, so that the hand-over check below does not see
 *       the vehicle which is letting go of the list.
 */
void OrderList::FreeChain(bool keep_orderlist)
{
	/* R3R: never destroy an order list another vehicle is still running -- the
	 * couple-priority borrow is not registered as a shared order list, so this
	 * cannot be decided by IsShared()/num_vehicles. Hand the list over *untouched*
	 * (the check therefore has to come before the orders are cleared) and re-point
	 * the shared registration at a vehicle which still uses it. Otherwise the
	 * remaining user is left with a dangling orders pointer -- the reported
	 * crash-20260917T130637Z.log. */
	if (!keep_orderlist) {
		if (Vehicle *other = R3RFindOrderListReferrer(this, nullptr)) {
			if (other->orders != this) {
				/* R3R (KI-465 修法 D): the only remaining user is a *follower* -- it ran
				 * this list through r3r_follow_orders while its own `orders` stayed its
				 * own (possibly empty) table. Hand the ownership over to it, otherwise
				 * the list would stay alive without any `orders` owner, which breaks the
				 * native invariant (`first_shared` ring must all point at the list, see
				 * DebugCheckSanity) and leaves no Initialize() anchor for save/load.
				 *
				 * Its own table is parked in orders_backup first; a follower of this
				 * design never has one parked there, so the single-level slot suffices. */
				OrderList *const own = other->orders;
				other->orders = this;
				other->r3r_follow_orders = nullptr;
				other->r3r_follow_owner = VehicleID::Invalid();
				other->r3r_orders_borrowed = false;
				if (own != nullptr) {
					if (other->orders_backup == nullptr) {
						other->orders_backup = own;
						other->orders_backup_real_index = 0;
						other->orders_backup_implicit_index = 0;
					} else {
						own->FreeChain(false);
					}
				}
				this->num_vehicles = 1;
			}
			Vehicle *new_first = other->IsPrimaryVehicle() ? other : other->First();
			if (new_first == nullptr) new_first = other;
			this->first_shared = new_first;
			return;
		}
	}

	/* R3R (第 417 轮 无主排程): an ownerless schedule has no vehicle to take
	 * type/owner from, and it was never registered in a destination reference
	 * list (Initialize(nullptr) skips RegisterOrderDestination), so unregistering
	 * would corrupt the station/waypoint order counters. */
	const Vehicle *const first_shared = this->GetFirstSharedVehicle();
	VehicleType type = VehicleType::Train;
	Owner owner = OWNER_NONE;
	if (first_shared != nullptr) {
		type = first_shared->type;
		owner = first_shared->owner;
	}
	for (Order *o : this->Orders()) {
		if (first_shared != nullptr) UnregisterOrderDestination(o, type, owner);
		if (!CleaningPool()) o->InvalidateGuiOnRemove();
	}
	this->orders.clear();

	if (keep_orderlist) {
		this->num_manual_orders = 0;
		this->timetable_duration = 0;
		this->total_duration = 0;
	} else {
		/* R3R (第 536 轮, KI-720): 上面那套"还有谁在用"只问了车辆
		 * (R3RFindOrderListReferrer() 扫 orders / orders_backup / r3r_follow_orders)。
		 * 段身份表的 R3RSegmentRecord::orders 与 Vehicle::r3r_pool_orders 不在它的视线里，
		 * 所以"只被段行指着的表"会走到这里被销毁，段行随即变成悬空指针。
		 *
		 * 那不会崩，但会让 R3RUpdateStateChecksum() 去读已 free 内存里的 index：
		 * 两端堆残留不同 ⇒ 凭空报一次 desync 并把客户端踢掉。2026-11-28 的三份服务端
		 * 日志就是这个形态（同一行 seg id=1：服务端 orders=93、客户端 orders=65257，
		 * 而 OrderList 池编号上限是 64000）。销毁前把 R3R 侧的引用全部摘掉，
		 * 让"这段没有自己的表"成为一个确定的状态。 */
		if (!CleaningPool()) R3RForgetOrderList(this);
		delete this;
	}
}

/**
 * Get the next order which will make the given vehicle stop at a station
 * or refit at a depot or evaluate a non-trivial condition.
 * @param next The order to start looking at.
 * @param hops The number of orders we have already looked at.
 * @param cargo_mask The bit set of cargoes that the we are looking at, this may be reduced to indicate the set of cargoes that the result is valid for. This may be 0 to ignore cargo types entirely.
 * @return Either of
 *         \li a station order
 *         \li a refitting depot order
 *         \li a non-trivial conditional order
 *         \li nullptr  if the vehicle won't stop anymore.
 */
const Order *OrderList::GetNextDecisionNode(const Order *next, uint hops, CargoTypes &cargo_mask) const
{
	if (hops > std::min<uint>(64, this->GetNumOrders()) || next == nullptr) return nullptr;

	/* R3R (第 619 轮): 空气区间里的订单默认不参与“下一站/货流”推断；只有挂着
	 * 「重连运行」属性的挂接命令之后、由行车记录自动填充的订单才算真实站点。 */
	{
		const VehicleOrderID r3r_air_idx = this->GetIndexOfOrder(next);
		if (R3RIsCoupleAirOrder(this, r3r_air_idx) && !R3RIsCoupleRecoupleRunOrder(this, r3r_air_idx)) {
			return this->GetNextDecisionNode(this->GetNext(next), hops + 1, cargo_mask);
		}
	}

	if (next->IsType(OT_CONDITIONAL)) {
		if (next->GetConditionVariable() != OrderConditionVariable::Unconditionally) return next;

		/* We can evaluate trivial conditions right away. They're conceptually
		 * the same as regular order progression. */
		return this->GetNextDecisionNode(
				this->GetOrderAt(next->GetConditionSkipToOrder()),
				hops + 1, cargo_mask);
	}

	if (next->IsType(OT_GOTO_DEPOT)) {
		if ((next->GetDepotActionType() & ODATFB_HALT) != 0) return nullptr;
		if (next->IsRefit()) return next;
	}

	bool can_load_or_unload = false;
	if ((next->IsType(OT_GOTO_STATION) || next->IsType(OT_IMPLICIT)) &&
			(next->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) == 0) {
		if (cargo_mask.None()) {
			can_load_or_unload = true;
		} else if (next->GetUnloadType() == OrderUnloadType::CargoTypeUnload || next->GetLoadType() == OrderLoadType::CargoTypeLoad) {
			/* This is a cargo-specific load/unload order.
			 * If the first cargo is both a no-load and no-unload order, skip it.
			 * Drop cargoes which don't match the first one. */
			can_load_or_unload = CargoMaskValueFilter<bool>(cargo_mask, [&](CargoType cargo) {
				return (next->GetCargoLoadType(cargo) != OrderLoadType::NoLoad) || (next->GetCargoUnloadType(cargo) != OrderUnloadType::NoUnload);
			});
		} else if ((next->GetLoadType() != OrderLoadType::NoLoad) || (next->GetUnloadType() != OrderUnloadType::NoUnload)) {
			can_load_or_unload = true;
		}
	}

	if (!can_load_or_unload) {
		return this->GetNextDecisionNode(this->GetNext(next), hops + 1, cargo_mask);
	}

	return next;
}

/**
 * Recursively determine the next deterministic station to stop at.
 * @param next_station The next stations that we have already seen, and might be adding to.
 * @param v The vehicle we're looking at.
 * @param CargoTypes cargo_mask Bit-set of the cargo IDs of interest. This may be 0 to ignore cargo types entirely.
 * @param first Order to start searching at or nullptr to start at cur_implicit_order_index + 1.
 * @param hops Number of orders we have already looked at.
 * @return A CargoMaskedStationIDVector of the cargo mask the result is valid for, and the next stopping station or StationID::Invalid().
 * @pre The vehicle is currently loading and v->last_station_visited is meaningful.
 * @note This function may draw a random number. Don't use it from the GUI.
 */
CargoMaskedStationIDVector OrderList::GetNextStoppingStation(const Vehicle *v, CargoTypes cargo_mask, const Order *first, uint hops) const
{
	static std::vector<bool> seen_orders_container;

	/* R3R (第 598 轮): stations collected by the outermost call when multi-stop
	 * boarding is enabled. See the tail of this function. */
	static StationIDVector r3r_stops_container;

	/* R3R (第 631 轮, KI-867): how many upcoming stops to advertise, configurable
	 * per game session via order.r3r_multi_stop_max_stops (default 6). */
	const uint r3r_max_stops = std::max<uint>(1, _settings_game.order.r3r_multi_stop_max_stops);

	/* R3R (第 598 轮): only the outermost call collects; the recursive calls made
	 * for conditional branches keep their native "union of both branches"
	 * semantics and must not touch the shared container. */
	const bool r3r_multi_stop = (hops == 0) && _settings_game.order.r3r_multi_stop_boarding;

	if (hops == 0) {
		if (this->GetNumOrders() == 0) return CargoMaskedStationIDVector(cargo_mask); // No orders at all
		seen_orders_container.assign(this->GetNumOrders(), false);
		r3r_stops_container.clear();
	}

	const Order *next = first;
	if (first == nullptr) {
		next = this->GetOrderAt(v->cur_implicit_order_index);
		if (next == nullptr) {
			next = this->GetFirstOrder();
			if (next == nullptr) return CargoMaskedStationIDVector(cargo_mask);
		} else {
			/* GetNext never returns nullptr if there is a valid station in the list.
			 * As the given "next" is already valid and a station in the list, we
			 * don't have to check for nullptr here. */
			next = this->GetNext(next);
			assert(next != nullptr);
		}
	}

	const std::span<Order> order_span = v->GetEffectiveOrders()->GetOrderVector();
	auto seen_order = [&](const Order *o) -> std::vector<bool>::reference { return seen_orders_container[o - order_span.data()]; };

	/* R3R (第 598 轮): was a do { ... } while (skip-type) loop ending in a single
	 * `return single station`. It is now an unconditional loop whose "skip type"
	 * case reproduces the old behaviour exactly (the body re-runs, sees that the
	 * node was already handled, and bails out), while the "real stop" case either
	 * returns that one station (native) or records it and walks on (multi-stop). */
	for (;;) {
		if (seen_order(next)) break; // Already handled

		const Order *decision_node = this->GetNextDecisionNode(next, ++hops, cargo_mask);

		if (decision_node == nullptr || seen_order(decision_node)) break; // Invalid or already handled

		seen_order(next) = true;
		seen_order(decision_node) = true;

		next = decision_node;

		/* Resolve possibly nested conditionals by estimation. */
		while (next->IsType(OT_CONDITIONAL)) {
			/* We return both options of conditional orders. */
			const Order *skip_to = &(order_span[next->GetConditionSkipToOrder()]);
			if (!seen_order(skip_to)) skip_to = this->GetNextDecisionNode(skip_to, hops, cargo_mask);
			const Order *advance = this->GetNext(next);
			if (!seen_order(advance)) advance = this->GetNextDecisionNode(advance, hops, cargo_mask);

			if (advance == nullptr || advance == first || skip_to == advance || seen_order(advance)) {
				next = (skip_to == first) ? nullptr : skip_to;
			} else if (skip_to == nullptr || skip_to == first || seen_order(skip_to)) {
				next = (advance == first) ? nullptr : advance;
			} else {
				CargoMaskedStationIDVector st1 = this->GetNextStoppingStation(v, cargo_mask, skip_to, hops);
				cargo_mask &= st1.cargo_mask;
				CargoMaskedStationIDVector st2 = this->GetNextStoppingStation(v, cargo_mask, advance, hops);
				st1.cargo_mask &= st2.cargo_mask;
				st1.station.insert(st1.station.end(), st2.station.begin(), st2.station.end());
				return st1;
			}

			if (next == nullptr || seen_order(next)) return CargoMaskedStationIDVector(cargo_mask);
			++hops;
		}

		/* Don't return a next stop if the vehicle has to unload everything. */
		if ((next->IsType(OT_GOTO_STATION) || next->IsType(OT_IMPLICIT)) &&
				next->GetDestination() == v->last_station_visited && cargo_mask.Any()) {
			/* This is a cargo-specific load/unload order.
			 * Don't return a next stop if first cargo has transfer or unload set.
			 * Drop cargoes which don't match the first one. */
			bool invalid = CargoMaskValueFilter<bool>(cargo_mask, [&](CargoType cargo) {
				const OrderUnloadType unload_type = next->GetCargoUnloadType(cargo);
				return unload_type == OrderUnloadType::Transfer || unload_type == OrderUnloadType::Unload;
			});
			if (invalid) break;
		}

		/* Not a place the vehicle really stops at: same as repeating the old
		 * do-while body, which then bails out on the "already handled" check. */
		if (next->IsType(OT_GOTO_DEPOT) || next->IsSlotCounterOrder() || next->IsType(OT_DUMMY) || next->IsType(OT_LABEL) || next->IsType(OT_DECOUPLE)
				|| (next->IsBaseStationOrder() && next->GetDestination() == v->last_station_visited)) {
			continue;
		}

		const StationID station = next->GetDestination().ToStationID();
		if (!r3r_multi_stop) return CargoMaskedStationIDVector(cargo_mask, { station });

		/* R3R (第 631 轮, KI-867): 多站上车名单加「回环/折返」守卫。
		 *  ① 遇到已收集过的站点、或回到了当前站（last_station_visited）⇒ 路线已回环，
		 *     立即停止收集（之前只去重但仍继续往后收，会把回程之后的车站也收进来）；
		 *  ② 几何折返守卫：若本车先朝下一站开出去、再折回来才能到候选站
		 *     （上一停靠站到候选站的距离 > 本车当前站到候选站的距离），
		 *     则该候选站及其后的站都不再收集 —— 与第 629 轮货物转车绕远惩罚同一判据，
		 *     旅客留在本站等回程车更优，不应提前上车绕一圈。 */
		if (station == v->last_station_visited) break;
		{
			bool already = false;
			for (StationID st : r3r_stops_container) {
				if (st == station) { already = true; break; }
			}
			if (already) break;
		}
		if (!r3r_stops_container.empty()) {
			const Station *const cur_st = Station::GetIfValid(v->last_station_visited);
			const Station *const prev_st = Station::GetIfValid(r3r_stops_container.back());
			const Station *const new_st = Station::GetIfValid(station);
			if (cur_st != nullptr && prev_st != nullptr && new_st != nullptr &&
					DistanceMaxPlusManhattan(prev_st->xy, new_st->xy) > DistanceMaxPlusManhattan(cur_st->xy, new_st->xy)) {
				break;
			}
		}

		/* R3R (第 598 轮): record the stop and keep walking the order cycle, so the
		 * loading vehicle may also take cargo whose next hop is one of its later
		 * stops. "Getting off" is still decided per station in Stage(). */
		r3r_stops_container.push_back(station);
		if (r3r_stops_container.size() >= r3r_max_stops) break;

		next = this->GetNext(next);
	}

	if (r3r_multi_stop && !r3r_stops_container.empty()) {
		return CargoMaskedStationIDVector(cargo_mask, r3r_stops_container);
	}
	return CargoMaskedStationIDVector(cargo_mask);
}

/* ===================== R3R (第 581 轮): 提前配对锚点 =====================
 *
 * 语义见 order_base.h 的 HasCouplePrepAnchor() 注释。这里只放"编辑期"的判定与
 * 维护：合法性、编辑后的重映射与失效清理。运行期（配对扫描、停住判据）在
 * train_cmd.cpp。
 *
 * 玩家口径（2026-12-10）：
 *  - D4：锚点只允许"前往"类命令（车站 / 路点 / 车库）；
 *  - E2：锚点到挂接命令之间的区间**不允许**条件跳转；
 *  - D4/D5：区间内不允许解挂、等挂、另一条挂接命令；
 *  - D6：车库型挂接命令不支持提前配对；
 *  - D2：锚点被删除 ⇒ 属性直接清空（不顺延到原位）；
 *  - D3：移动/交换订单时锚点跟随它指向的那条命令。
 */

/** R3R (第 581 轮): may @p o be an anchor (a "go to ..." command)? */
static bool R3RCouplePrepAnchorTypeAllowed(const Order *o)
{
	if (o == nullptr) return false;
	/* R3R (第 628 轮, KI-860 玩家要求): 提前配对只允许锚在前往车站/车库上；
	 * 路点作锚点不安全，禁止设置（已有存档里的旧路点锚点也会被 R3RCouplePrepAnchorValid
	 * 判为无效并在执行/显示层忽略）。 */
	return o->IsType(OT_GOTO_STATION) || o->IsType(OT_GOTO_DEPOT);
}

/** R3R (第 581 轮): is @p o one of the order types forbidden inside the window? */
static bool R3RCouplePrepAnchorForbidden(const Order *o)
{
	if (o == nullptr) return true;
	return o->IsType(OT_DECOUPLE) || o->IsType(OT_WAIT_COUPLE) ||
			o->IsType(OT_GOTO_COUPLE) || o->IsType(OT_CONDITIONAL);
}

bool R3RCouplePrepAnchorValid(const OrderList *list, VehicleOrderID couple_index, VehicleOrderID anchor_index)
{
	if (list == nullptr) return false;
	const uint num = list->GetNumOrders();
	if (num < 2) return false;
	if (couple_index >= num || anchor_index >= num) return false;
	if (couple_index == anchor_index) return false;

	const Order *const couple = list->GetOrderAt(couple_index);
	if (couple == nullptr || !couple->IsType(OT_GOTO_COUPLE)) return false;
	/* R3R (D6): a depot-targeted coupling order has no platform line to anchor on. */
	if (couple->GetCoupleIsDepot()) return false;

	if (!R3RCouplePrepAnchorTypeAllowed(list->GetOrderAt(anchor_index))) return false;

	/* Walk the *ring* from the anchor to the coupling order. Comparing indices
	 * numerically would reject the perfectly normal case where the anchor sits at
	 * the end of the list and the coupling order at the beginning. */
	for (uint step = 1; step < num; step++) {
		const VehicleOrderID idx = static_cast<VehicleOrderID>((anchor_index + step) % num);
		if (idx == couple_index) return true;
		if (R3RCouplePrepAnchorForbidden(list->GetOrderAt(idx))) return false;
	}
	return false;
}

bool R3RCouplePrepAnchorValid(const OrderList *list, VehicleOrderID couple_index)
{
	if (list == nullptr || couple_index >= list->GetNumOrders()) return false;
	const Order *const couple = list->GetOrderAt(couple_index);
	if (couple == nullptr || !couple->HasCouplePrepAnchor()) return false;
	return R3RCouplePrepAnchorValid(list, couple_index, couple->GetCouplePrepAnchor());
}

void R3RRecalcCouplePrepAnchors(OrderList *list)
{
	if (list == nullptr) return;
	const uint num = list->GetNumOrders();
	for (uint i = 0; i < num; i++) {
		const VehicleOrderID idx = static_cast<VehicleOrderID>(i);
		Order *const o = list->GetOrderAt(idx);
		if (o == nullptr || !o->IsType(OT_GOTO_COUPLE) || !o->HasCouplePrepAnchor()) continue;
		if (!R3RCouplePrepAnchorValid(list, idx)) o->SetCouplePrepAnchor(INVALID_VEH_ORDER_ID);
	}
}

VehicleOrderID R3RCouplePrepAnchorUser(const OrderList *list, VehicleOrderID index)
{
	if (list == nullptr) return INVALID_VEH_ORDER_ID;
	const uint num = list->GetNumOrders();
	for (uint i = 0; i < num; i++) {
		const VehicleOrderID ci = static_cast<VehicleOrderID>(i);
		if (ci == index) continue;
		const Order *const o = list->GetOrderAt(ci);
		if (o == nullptr || !o->HasCouplePrepAnchor()) continue;
		if (o->GetCouplePrepAnchor() != index) continue;
		if (!R3RCouplePrepAnchorValid(list, ci)) continue;
		return ci;
	}
	return INVALID_VEH_ORDER_ID;
}

/**
 * R3R (第 581 轮, D3): remap every stored anchor with the same index mapping the
 * vehicles' cursors get, so an anchor keeps pointing at the command it named.
 */
static void R3RRemapCouplePrepAnchors(OrderList *list, VehicleOrderID from, VehicleOrderID to, uint16_t count)
{
	if (list == nullptr) return;
	const uint num = list->GetNumOrders();
	auto adjust = [&](VehicleOrderID idx) -> VehicleOrderID {
		if (idx >= num) return idx;
		if (idx >= from && idx < from + count) return static_cast<VehicleOrderID>(to + (idx - from));
		if (idx > from && idx <= to) return static_cast<VehicleOrderID>(idx - count);
		if (idx < from && idx >= to) return static_cast<VehicleOrderID>(idx + count);
		return idx;
	};
	for (uint i = 0; i < num; i++) {
		Order *const o = list->GetOrderAt(static_cast<VehicleOrderID>(i));
		if (o == nullptr || !o->IsType(OT_GOTO_COUPLE) || !o->HasCouplePrepAnchor()) continue;
		o->SetCouplePrepAnchor(adjust(o->GetCouplePrepAnchor()));
	}
}

/**
 * Insert a new order into the order chain.
 * @param ins_order is the order to insert into the chain.
 * @param index is the position where the order is supposed to be inserted.
 */
void OrderList::InsertOrderAt(Order &&ins_order, VehicleOrderID index)
{
	if (index >= this->orders.size()) {
		index = (VehicleOrderID)this->orders.size();
	}

	/* R3R (第 581 轮): every anchor at or behind the insertion point shifts with
	 * its order, so an anchor keeps naming the same command (D3). */
	for (Order &o : this->orders) {
		if (!o.IsType(OT_GOTO_COUPLE) || !o.HasCouplePrepAnchor()) continue;
		const VehicleOrderID anchor = o.GetCouplePrepAnchor();
		if (anchor >= index) o.SetCouplePrepAnchor(static_cast<VehicleOrderID>(anchor + 1));
	}

	Order *new_order = &*this->orders.emplace(this->orders.begin() + index, std::move(ins_order));

	if (!new_order->IsType(OT_IMPLICIT)) ++this->num_manual_orders;
	if (!new_order->IsType(OT_CONDITIONAL)) {
		this->timetable_duration += new_order->GetTimetabledWait() + new_order->GetTimetabledTravel();
		this->total_duration += new_order->GetWaitTime() + new_order->GetTravelTime();
	}
	/* R3R (第 417 轮 无主排程): an ownerless list has no vehicle to derive the
	 * destination reference owner from; it is registered when a vehicle adopts it. */
	const Vehicle *const first_shared = this->GetFirstSharedVehicle();
	if (first_shared != nullptr) RegisterOrderDestination(new_order, first_shared->type, first_shared->owner);

	/* We can visit oil rigs and buoys that are not our own. They will be shown in
	 * the list of stations. So, we need to invalidate that window if needed. */
	if (new_order->IsType(OT_GOTO_STATION) || new_order->IsType(OT_GOTO_WAYPOINT)) {
		BaseStation *bs = BaseStation::Get(new_order->GetDestination().ToStationID());
		if (bs->owner == OWNER_NONE) InvalidateWindowClassesData(WindowClass::StationList);
	}

	/* R3R (第 581 轮, D4/E2/D6): the insertion may have put a forbidden command into
	 * a window, or moved the coupling order in front of its anchor. */
	R3RRecalcCouplePrepAnchors(this);
}


/**
 * Remove an order from the order list and delete it.
 * @param index is the position of the order which is to be deleted.
 */
void OrderList::DeleteOrderAt(VehicleOrderID index)
{
	if (index >= this->GetNumOrders()) return;

	/* R3R (第 581 轮): an anchor naming the deleted order is dropped outright (D2:
	 * "干脆清空属性"), every later anchor shifts back with its order (D3). Done on
	 * the pre-delete coordinates, before the element goes away. */
	for (Order &o : this->orders) {
		if (!o.IsType(OT_GOTO_COUPLE) || !o.HasCouplePrepAnchor()) continue;
		const VehicleOrderID anchor = o.GetCouplePrepAnchor();
		if (anchor == index) {
			o.SetCouplePrepAnchor(INVALID_VEH_ORDER_ID);
		} else if (anchor > index) {
			o.SetCouplePrepAnchor(static_cast<VehicleOrderID>(anchor - 1));
		}
	}

	Order *to_remove = &(this->orders[index]);

	if (!to_remove->IsType(OT_IMPLICIT)) --this->num_manual_orders;
	if (!to_remove->IsType(OT_CONDITIONAL)) {
		this->timetable_duration -= (to_remove->GetTimetabledWait() + to_remove->GetTimetabledTravel());
		this->total_duration -= (to_remove->GetWaitTime() + to_remove->GetTravelTime());
	}
	/* R3R (第 417 轮 无主排程): ownerless lists were never registered. */
	const Vehicle *const first_shared = this->GetFirstSharedVehicle();
	if (first_shared != nullptr) UnregisterOrderDestination(to_remove, first_shared->type, first_shared->owner);

	to_remove->InvalidateGuiOnRemove();

	this->orders.erase(this->orders.begin() + index);

	/* R3R (第 581 轮): the shift above can make an anchor illegal (e.g. a forbidden
	 * command now sits inside the window); validate the whole list. */
	R3RRecalcCouplePrepAnchors(this);
}

/**
 * Move an order to another position within the order list.
 * @param from is the zero-based position of the orders to move.
 * @param to is the zero-based position where the orders are moved to.
 * @param count is the number of orders to move
 */
void OrderList::MoveOrders(VehicleOrderID from, VehicleOrderID to, uint16_t count)
{
	if (count == 0 || from >= this->GetNumOrders() || to >= this->GetNumOrders() || from == to) return;

	if (from < to) {
		if (to < from + count) return;
		/* Rotate from towards end */
		const auto it = this->orders.begin();
		std::rotate(it + from, it + from + count, it + to + count);
	} else {
		if (from + count > this->GetNumOrders()) return;
		/* Rotate from towards begin */
		const auto it = this->orders.begin();
		std::rotate(it + to, it + from, it + from + count);
	}

	/* R3R (第 581 轮, D3): anchors follow the commands they name through the move,
	 * with exactly the mapping CmdMoveOrder() gives the vehicles' cursors. */
	R3RRemapCouplePrepAnchors(this, from, to, count);
	R3RRecalcCouplePrepAnchors(this);
}

/**
 * Removes the vehicle from the shared order list.
 * @note This is supposed to be called when the vehicle is still in the chain
 * @param v vehicle to remove from the list
 */
void OrderList::RemoveVehicle(Vehicle *v)
{
	--this->num_vehicles;
	if (v == this->first_shared) this->first_shared = v->NextShared();
}

/**
 * Checks whether all orders of the list have a filled timetable.
 * @return whether all orders have a filled timetable.
 */
bool OrderList::IsCompleteTimetable() const
{
	const uint num = this->GetNumOrders();
	for (VehicleOrderID index = 0; index < num; index++) {
		const Order *const o = this->GetOrderAt(index);
		if (o == nullptr) return false;
		/* Implicit orders are, by definition, not timetabled. */
		if (o->IsType(OT_IMPLICIT)) continue;
		/* R3R (KI-541): an "air" placeholder is a written-down reference, not a
		 * command that is ever executed, so it can never be measured. A missing
		 * time on it must not make the whole schedule unusable (that would block
		 * timetable separation, autofill and "set start time for all"). A time
		 * that *is* written on it is still counted by UpdateTimetableDuration(). */
		if (R3RIsCoupleAirOrder(this, index)) continue;
		if (!o->IsCompletelyTimetabled()) return false;
	}
	return true;
}

#ifdef WITH_ASSERT
/**
 * Checks for internal consistency of order list. Triggers assertion if something is wrong.
 */
void OrderList::DebugCheckSanity() const
{
	VehicleOrderID check_num_orders = 0;
	VehicleOrderID check_num_manual_orders = 0;
	uint check_num_vehicles = 0;
	Ticks check_timetable_duration = 0;
	Ticks check_total_duration = 0;

	Debug(misc, 6, "Checking OrderList {} for sanity...", this->index);

	for (const Order *o : this->Orders()) {
		++check_num_orders;
		if (!o->IsType(OT_IMPLICIT)) ++check_num_manual_orders;
		if (!o->IsType(OT_CONDITIONAL)) {
			check_timetable_duration += o->GetTimetabledWait() + o->GetTimetabledTravel();
			check_total_duration += o->GetWaitTime() + o->GetTravelTime();
		}
	}
	assert_msg(this->GetNumOrders() == check_num_orders, "{}, {}", this->GetNumOrders(), check_num_orders);
	assert_msg(this->num_manual_orders == check_num_manual_orders, "{}, {}", this->num_manual_orders, check_num_manual_orders);
	assert_msg(this->timetable_duration == check_timetable_duration, "{}, {}", this->timetable_duration, check_timetable_duration);
	assert_msg(this->total_duration == check_total_duration, "{}, {}", this->total_duration, check_total_duration);

	for (const Vehicle *v = this->first_shared; v != nullptr; v = v->NextShared()) {
		++check_num_vehicles;
		assert_msg(v->orders == this, "{}, {}", fmt::ptr(v->orders), fmt::ptr(this));
	}
	assert_msg(this->num_vehicles == check_num_vehicles, "{}, {}", this->num_vehicles, check_num_vehicles);
	Debug(misc, 6, "... detected {} orders ({} manual), {} vehicles, {} timetabled, {} total",
			this->GetNumOrders(), this->num_manual_orders,
			this->num_vehicles, this->timetable_duration, this->total_duration);
}
#endif

/**
 * Checks whether the order goes to a station or not, i.e. whether the
 * destination is a station
 * @param v the vehicle to check for
 * @param o the order to check
 * @return true if the destination is a station
 */
static inline bool OrderGoesToStation(const Vehicle *v, const Order *o)
{
	return o->IsType(OT_GOTO_STATION) ||
			(v->type == VehicleType::Aircraft && o->IsType(OT_GOTO_DEPOT) && !(o->GetDepotActionType() & ODATFB_NEAREST_DEPOT) && o->GetDestination() != StationID::Invalid());
}

/**
 * Checks whether the order goes to a road depot
 * @param v the vehicle to check for
 * @param o the order to check
 * @return true if the destination is a road depot
 */
static inline bool OrderGoesToRoadDepot(const Vehicle *v, const Order *o)
{
	return (v->type == VehicleType::Road) && o->IsType(OT_GOTO_DEPOT) && !(o->GetDepotActionType() & ODATFB_NEAREST_DEPOT);
}

/**
 * Delete all news items regarding defective orders about a vehicle
 * This could kill still valid warnings (for example about void order when just
 * another order gets added), but assume the company will notice the problems,
 * when they're changing the orders.
 * @param v The vehicle to remove the order news for.
 */
static void DeleteOrderWarnings(const Vehicle *v)
{
	DeleteVehicleNews(v->index, AdviceType::Order);
}

/**
 * Returns a tile somewhat representing the order destination (not suitable for pathfinding).
 * @param v The vehicle to get the location for, or nullptr when the order belongs to an
 *          ownerless (loose) schedule. R3R (KI-619).
 * @param airport Get the airport tile and not the station location for aircraft.
 * @return destination of order, or INVALID_TILE if none.
 */
TileIndex Order::GetLocation(const Vehicle *v, bool airport) const
{
	switch (this->GetType()) {
		case OT_GOTO_WAYPOINT:
		case OT_GOTO_STATION:
		case OT_IMPLICIT:
			if (airport && v != nullptr && v->type == VehicleType::Aircraft) return Station::Get(this->GetDestination().ToStationID())->airport.tile;
			return BaseStation::Get(this->GetDestination().ToStationID())->xy;

		case OT_GOTO_DEPOT:
			if (this->GetDepotActionType() & ODATFB_NEAREST_DEPOT) return INVALID_TILE;
			if (this->GetDestination() == DepotID::Invalid()) return INVALID_TILE;
			return (v != nullptr && v->type == VehicleType::Aircraft) ? Station::Get(this->GetDestination().ToStationID())->xy : Depot::Get(this->GetDestination().ToDepotID())->xy;

		default:
			return INVALID_TILE;
	}
}

/**
 * Returns a tile somewhat representing the order's auxiliary location (not related to vehicle movement).
 * @param secondary Whether to return a second auxiliary location, if available.
 * @return auxiliary location of order, or INVALID_TILE if none.
 */
TileIndex Order::GetAuxiliaryLocation(bool secondary) const
{
	if (this->IsType(OT_CONDITIONAL)) {
		if (secondary && ConditionVariableTestsCargoWaitingAmount(this->GetConditionVariable()) && this->HasConditionViaStation()) {
			const Station *st = Station::GetIfValid(this->GetConditionViaStationID());
			if (st != nullptr) return st->xy;
		}
		if (ConditionVariableHasStationID(this->GetConditionVariable())) {
			const Station *st = Station::GetIfValid(this->GetConditionStationID());
			if (st != nullptr) return st->xy;
		}
	}
	if (this->IsType(OT_LABEL) && IsDestinationOrderLabelSubType(this->GetLabelSubType())) {
		const BaseStation *st = BaseStation::GetIfValid(this->GetDestination().ToStationID());
		if (st != nullptr) return st->xy;
	}
	return INVALID_TILE;
}

/**
 * Get the distance between two orders of a vehicle. Conditional orders are resolved
 * and the bigger distance of the two order branches is returned.
 * @param prev Origin order.
 * @param cur Destination order.
 * @param v The vehicle to get the distance for.
 * @param conditional_depth Internal param for resolving conditional orders.
 * @return Maximum distance between the two orders.
 */
uint GetOrderDistance(const Order *prev, const Order *cur, const Vehicle *v, int conditional_depth)
{
	if (cur->IsType(OT_CONDITIONAL)) {
		if (conditional_depth > std::min<int>(64, v->GetNumOrders())) return 0;

		conditional_depth++;

		int dist1 = GetOrderDistance(prev, v->GetOrder(cur->GetConditionSkipToOrder()), v, conditional_depth);
		int dist2 = GetOrderDistance(prev, v->GetEffectiveOrders()->GetNext(cur), v, conditional_depth);
		return std::max(dist1, dist2);
	}

	TileIndex prev_tile = prev->GetLocation(v, true);
	TileIndex cur_tile = cur->GetLocation(v, true);
	if (prev_tile == INVALID_TILE || cur_tile == INVALID_TILE) return 0;
	return v->type == VehicleType::Aircraft ? DistanceSquare(prev_tile, cur_tile) : DistanceManhattan(prev_tile, cur_tile);
}

/**
 * Add an order to the orderlist of a vehicle.
 * @return the cost of this operation or an error
 */
/**
 * R3R (KI-132): is this vehicle's order list also held by a vehicle of another
 * company inside the same physical chain?
 *
 * After a cross-company R3R coupling the merged head borrows the schedule of a
 * foreign segment (see Couple() in train_cmd.cpp): both vehicles then point at
 * the same OrderList while belonging to different companies. OrderList carries
 * no owner of its own, so the list is attributed through the vehicles that hold
 * it -- walk the physical chain of @a v and look for a differently owned vehicle
 * carrying the very same OrderList pointer.
 *
 * The native permission checks only look at the company of the vehicle being
 * commanded, so without this test the owner of the chain head could edit (and
 * later execute) another company's schedule just by having coupled onto it.
 *
 * @param v Vehicle to test.
 * @return true when the order list is shared with another company.
 */
extern Owner R3RGetChainControlOwner(const Vehicle *v);

/**
 * R3R (round 647): permission for editing a vehicle's schedule.
 *
 * In a chain which spans companies, the chain runs the schedule of its control
 * segment (the segment with the lowest r3r_priority). The owner of that control
 * segment -- and only that company -- has the right to edit the schedule,
 * regardless of who owns the physical chain head. Single-company chains keep
 * the native owner check.
 */
static CommandCost R3RCheckScheduleEditOwnership(const Vehicle *v)
{
	if (v == nullptr) return CMD_ERROR;
	if (v->type == VehicleType::Train) return CheckOwnership(R3RGetChainControlOwner(v));
	return CheckOwnership(v->owner);
}

static bool R3ROrdersSharedWithOtherCompany(const Vehicle *v)
{
	/* R3R (round 647): replaces the KI-132 blanket refusal. The schedule belongs
	 * to the control segment; its owner company may edit it, every other company
	 * sharing the physical chain must not. */
	if (v == nullptr || v->type != VehicleType::Train) return false;
	const OrderList *const ol = v->GetEffectiveOrders();
	if (ol == nullptr) return false;
	return R3RGetChainControlOwner(v) != _current_company;
}

CommandCost CmdInsertOrder(DoCommandFlags flags, const InsertOrderCmdData &data)
{
	Order new_order{};
	MemberPtrsTie(new_order, Order::GetCmdRefFields()) = data.new_order;

	return CmdInsertOrderIntl(flags, Vehicle::GetIfValid(data.veh), data.sel_ord, new_order, {});
}

/**
 * Duplicate an order in the orderlist of a vehicle.
 * @param flags operation to perform
 * @param veh_id ID of the vehicle
 * @param sel_ord The order to duplicate
 * @return the cost of this operation or an error
 */
CommandCost CmdDuplicateOrder(DoCommandFlags flags, VehicleID veh_id, VehicleOrderID sel_ord)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);

	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	if (sel_ord >= v->GetNumOrders()) return CMD_ERROR;

	const Order *src_order = v->GetOrder(sel_ord);
	if (src_order == nullptr) return CMD_ERROR;

	Order new_order(*src_order);
	new_order.SetTravelTimetabled(false);
	new_order.SetTravelTime(0);
	new_order.SetTravelFixed(false);
	new_order.SetDispatchScheduleIndex(-1);
	CommandCost cost = CmdInsertOrderIntl(flags, v, sel_ord + 1, new_order, CmdInsertOrderIntlFlag::AllowLoadByCargoType);
	if (cost.Failed()) return cost;
	return CommandCost();
}

/**
 * Edit the colour of the vehicle's route overlay.
 * @param flags type of operation
 * @param veh_id ID of the vehicle
 * @param colour colour
 * @return the cost of this operation or an error
 */
CommandCost CmdSetRouteOverlayColour(DoCommandFlags flags, VehicleID veh_id, Colours colour)
{
	if (colour >= Colours::End) return CMD_ERROR;

	Vehicle *v = Vehicle::GetIfValid(veh_id);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle() || v->GetEffectiveOrders() == nullptr) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		v->GetEffectiveOrders()->SetRouteOverlayColour(colour);
	}
	return CommandCost();
}

static CommandCost PreInsertOrderCheck(Vehicle *v, const Order &new_order, CmdInsertOrderIntlFlags insert_flags)
{
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	/* Check if the inserted order is to the correct destination (owner, type),
	 * and has the correct flags if any */
	switch (new_order.GetType()) {
		case OT_GOTO_STATION: {
			const Station *st = Station::GetIfValid(new_order.GetDestination().ToStationID());
			if (st == nullptr) return CMD_ERROR;

			if (st->owner != OWNER_NONE) {
				CommandCost ret = CheckInfraUsageAllowed(v->type, st->owner);
				if (ret.Failed()) return ret;
			}

			if (!CanVehicleUseStation(v, st)) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_ADD_ORDER, GetVehicleCannotUseStationReason(v, st));
			for (Vehicle *u = v->FirstShared(); u != nullptr; u = u->NextShared()) {
				if (!CanVehicleUseStation(u, st)) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_ADD_ORDER_SHARED, GetVehicleCannotUseStationReason(u, st));
			}

			/* Non stop only allowed for ground vehicles. */
			if (new_order.GetNonStopType() != ONSF_STOP_EVERYWHERE && !v->IsGroundVehicle()) return CMD_ERROR;
			if (_settings_game.order.nonstop_only && !(new_order.GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) && v->IsGroundVehicle()) return CMD_ERROR;

			/* Filter invalid load/unload types. */
			switch (new_order.GetLoadType()) {
				case OrderLoadType::CargoTypeLoad:
					if (insert_flags.Test(CmdInsertOrderIntlFlag::AllowLoadByCargoType)) break;
					return CMD_ERROR;

				case OrderLoadType::LoadIfPossible:
				case OrderLoadType::NoLoad:
					break;

				case OrderLoadType::FullLoad:
				case OrderLoadType::FullLoadAny:
					if (!insert_flags.Test(CmdInsertOrderIntlFlag::NoUnbunchChecks) && v->HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_FULL_LOAD);
					break;

				default:
					return CMD_ERROR;
			}
			switch (new_order.GetUnloadType()) {
				case OrderUnloadType::UnloadIfPossible:
				case OrderUnloadType::Unload:
				case OrderUnloadType::Transfer:
				case OrderUnloadType::NoUnload:
					break;
				case OrderUnloadType::CargoTypeUnload:
					if (insert_flags.Test(CmdInsertOrderIntlFlag::AllowLoadByCargoType)) break;
					return CMD_ERROR;
				default: return CMD_ERROR;
			}

			/* Filter invalid stop locations */
			switch (new_order.GetStopLocation()) {
				case OrderStopLocation::NearEnd:
				case OrderStopLocation::Middle:
				case OrderStopLocation::Through:
					if (v->type != VehicleType::Train) return CMD_ERROR;
					[[fallthrough]];

				case OrderStopLocation::FarEnd:
					break;

				default:
					return CMD_ERROR;
			}

			break;
		}

		case OT_GOTO_DEPOT: {
			if ((new_order.GetDepotActionType() & ODATFB_NEAREST_DEPOT) == 0) {
				if (v->type == VehicleType::Aircraft) {
					const Station *st = Station::GetIfValid(new_order.GetDestination().ToStationID());

					if (st == nullptr) return CMD_ERROR;

					CommandCost ret = CheckInfraUsageAllowed(v->type, st->owner);
					if (ret.Failed()) return ret;

					if (!CanVehicleUseStation(v, st) || !st->airport.HasHangar()) {
						return CMD_ERROR;
					}
				} else {
					const Depot *dp = Depot::GetIfValid(new_order.GetDestination().ToDepotID());

					if (dp == nullptr) return CMD_ERROR;

					CommandCost ret = CheckInfraUsageAllowed(v->type, GetTileOwner(dp->xy), dp->xy);
					if (ret.Failed()) return ret;

					switch (v->type) {
						case VehicleType::Train:
							if (!IsRailDepotTile(dp->xy)) return CMD_ERROR;
							break;

						case VehicleType::Road:
							if (!IsRoadDepotTile(dp->xy)) return CMD_ERROR;
							if ((GetPresentRoadTypes(dp->xy) & RoadVehicle::From(v)->compatible_roadtypes).None()) return CMD_ERROR;
							break;

						case VehicleType::Ship:
							if (!IsShipDepotTile(dp->xy)) return CMD_ERROR;
							break;

						default: return CMD_ERROR;
					}
				}
			}

			if (new_order.GetNonStopType() != ONSF_STOP_EVERYWHERE && !v->IsGroundVehicle()) return CMD_ERROR;
			if (_settings_game.order.nonstop_only && !(new_order.GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) && v->IsGroundVehicle()) return CMD_ERROR;

			/* Check depot order type is valid. */
			OrderDepotTypeFlags depot_order_type = new_order.GetDepotOrderType();
			if (depot_order_type.Test(OrderDepotTypeFlag::PartOfOrders)) depot_order_type.Reset(OrderDepotTypeFlag::Service);
			depot_order_type.Reset(OrderDepotTypeFlag::PartOfOrders);
			if (depot_order_type.Any()) return CMD_ERROR;

			if (new_order.GetDepotActionType() & ~(ODATFB_HALT | ODATFB_SELL | ODATFB_NEAREST_DEPOT | ODATFB_UNBUNCH)) return CMD_ERROR;

			/* Vehicles cannot have a "service if needed" order that also has a depot action. */
			if (new_order.GetDepotOrderType().Test(OrderDepotTypeFlag::Service) && (new_order.GetDepotActionType() & (ODATFB_HALT | ODATFB_UNBUNCH))) return CMD_ERROR;

			/* Check if we're allowed to have a new unbunching order. */
			if ((new_order.GetDepotActionType() & ODATFB_UNBUNCH)) {
				if (v->HasFullLoadOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_FULL_LOAD);
				if (!insert_flags.Test(CmdInsertOrderIntlFlag::AllowDuplicateUnbunch) && !insert_flags.Test(CmdInsertOrderIntlFlag::NoUnbunchChecks) && v->HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_ONLY_ONE_ALLOWED);
				if (v->HasConditionalOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_CONDITIONAL);
			}
			break;
		}

		case OT_GOTO_WAYPOINT: {
			const Waypoint *wp = Waypoint::GetIfValid(new_order.GetDestination().ToStationID());
			if (wp == nullptr) return CMD_ERROR;

			switch (v->type) {
				default: return CMD_ERROR;

				case VehicleType::Train: {
					if (!wp->facilities.Test(StationFacility::Train)) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_ADD_ORDER, STR_ERROR_NO_RAIL_WAYPOINT);

					CommandCost ret = CheckInfraUsageAllowed(v->type, wp->owner);
					if (ret.Failed()) return ret;
					break;
				}

				case VehicleType::Road: {
					if (!wp->facilities.Test(StationFacility::BusStop) && !wp->facilities.Test(StationFacility::TruckStop)) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_ADD_ORDER, STR_ERROR_NO_ROAD_WAYPOINT);

					CommandCost ret = CheckInfraUsageAllowed(v->type, wp->owner);
					if (ret.Failed()) return ret;
					break;
				}

				case VehicleType::Ship:
					if (!wp->facilities.Test(StationFacility::Dock)) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_ADD_ORDER, STR_ERROR_NO_BUOY);
					if (wp->owner != OWNER_NONE) {
						CommandCost ret = CheckInfraUsageAllowed(v->type, wp->owner);
						if (ret.Failed()) return ret;
					}
					break;
			}

			/* Order flags can be any of the following for waypoints:
			 * [non-stop]
			 * non-stop orders (if any) are only valid for trains/RVs */
			if (new_order.GetNonStopType() != ONSF_STOP_EVERYWHERE && !v->IsGroundVehicle()) return CMD_ERROR;
			if (_settings_game.order.nonstop_only && !(new_order.GetNonStopType() & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) && v->IsGroundVehicle()) return CMD_ERROR;
			break;
		}

		case OT_DECOUPLE: {
			/* Decoupling only makes sense for trains. */
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (new_order.GetDecouple() != ODF_NOTHING && new_order.GetDecouple() != ODF_DECOUPLE) return CMD_ERROR;
			break;
		}

		case OT_GOTO_COUPLE: {
			/* Coupling onto a consist only makes sense for trains. */
			if (v->type != VehicleType::Train) return CMD_ERROR;
			if (new_order.GetCoupleLoad() >= ODC_END) return CMD_ERROR;
			/* The order must carry a valid destination (station or depot); without it the
			 * train has nowhere to pathfind to and ends up spinning around. */
			if (new_order.GetCoupleIsDepot()) {
				if (!Depot::IsValidID(new_order.GetDestination().ToDepotID())) return CMD_ERROR;
			} else {
				if (!Station::IsValidID(new_order.GetDestination().ToStationID())) return CMD_ERROR;
			}
			break;
		}

		case OT_WAIT_COUPLE: {
			/* Waiting to be coupled only makes sense for trains. */
			if (v->type != VehicleType::Train) return CMD_ERROR;
			break;
		}

		case OT_CONDITIONAL: {
			VehicleOrderID skip_to = new_order.GetConditionSkipToOrder();
			if (skip_to != 0 && skip_to >= v->GetNumOrders() && !insert_flags.Test(CmdInsertOrderIntlFlag::NoConditionTargetCheck)) return CMD_ERROR; // Always allow jumping to the first (even when there is no order).
			if (new_order.GetConditionVariable() >= OrderConditionVariable::End) return CMD_ERROR;
			if (!insert_flags.Test(CmdInsertOrderIntlFlag::NoUnbunchChecks) && v->HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_CONDITIONAL);

			OrderConditionComparator occ = new_order.GetConditionComparator();
			if (occ >= OrderConditionComparator::End) return CMD_ERROR;
			switch (new_order.GetConditionVariable()) {
				case OrderConditionVariable::SlotOccupancy:
				case OrderConditionVariable::VehicleInSlot: {
					TraceRestrictSlotID slot{new_order.GetXDataLow()};
					if (slot != INVALID_TRACE_RESTRICT_SLOT_ID) {
						const TraceRestrictSlot *trslot = TraceRestrictSlot::GetIfValid(slot);
						if (trslot == nullptr) return CMD_ERROR;
						if (new_order.GetConditionVariable() == OrderConditionVariable::VehicleInSlot && trslot->vehicle_type != v->type) return CMD_ERROR;
						if (!trslot->IsUsableByOwner(v->owner)) return CMD_ERROR;
					}
					switch (occ) {
						case OrderConditionComparator::IsTrue:
						case OrderConditionComparator::IsFalse:
						case OrderConditionComparator::Equal:
						case OrderConditionComparator::NotEqual:
							break;

						default:
							return CMD_ERROR;
					}
					break;
				}

				case OrderConditionVariable::VehicleInSlotGroup: {
					TraceRestrictSlotGroupID slot_group{new_order.GetXDataLow()};
					if (slot_group != INVALID_TRACE_RESTRICT_SLOT_GROUP) {
						const TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(slot_group);
						if (sg == nullptr || sg->vehicle_type != v->type) return CMD_ERROR;
						if (!sg->CompanyCanReferenceSlotGroup(v->owner)) return CMD_ERROR;
					}
					switch (occ) {
						case OrderConditionComparator::IsTrue:
						case OrderConditionComparator::IsFalse:
							break;

						default:
							return CMD_ERROR;
					}
					break;
				}

				case OrderConditionVariable::CargoLoadPercentage:
					if (!CargoSpec::Get(new_order.GetConditionValue())->IsValid()) return CMD_ERROR;
					if (new_order.GetXData() > 100) return CMD_ERROR;
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::CargoWaitingAmount:
				case OrderConditionVariable::CargoWaitingAmountPercentage:
					if (!CargoSpec::Get(new_order.GetConditionValue())->IsValid()) return CMD_ERROR;
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::CargoWaiting:
				case OrderConditionVariable::CargoAcceptance:
					if (!CargoSpec::Get(new_order.GetConditionValue())->IsValid()) return CMD_ERROR;
					[[fallthrough]];
				case OrderConditionVariable::RequiresService:
					if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::Unconditionally:
					if (occ != OrderConditionComparator::Equal) return CMD_ERROR;
					if (new_order.GetConditionValue() != 0) return CMD_ERROR;
					break;

				case OrderConditionVariable::FreePlatforms:
				case OrderConditionVariable::DrivingBackwards:
					if (v->type != VehicleType::Train) return CMD_ERROR;
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::DispatchSlot: {
					if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) return CMD_ERROR;
					uint submode = GB(new_order.GetConditionValue(), ODCB_SRC_START, ODCB_SRC_COUNT);
					if (submode < ODCS_BEGIN || submode >= ODCS_END) return CMD_ERROR;
					break;
				}

				case OrderConditionVariable::Percent:
					if (occ != OrderConditionComparator::Equal) return CMD_ERROR;
					[[fallthrough]];
				case OrderConditionVariable::LoadPercentage:
				case OrderConditionVariable::Reliability:
				case OrderConditionVariable::MaxReliability:
					if (new_order.GetConditionValue() > 100) return CMD_ERROR;
					[[fallthrough]];

				default:
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;
			}
			break;
		}

		case OT_SLOT: {
			TraceRestrictSlotID data = new_order.GetDestination().ToSlotID();
			if (data != INVALID_TRACE_RESTRICT_SLOT_ID) {
				const TraceRestrictSlot *slot = TraceRestrictSlot::GetIfValid(data);
				if (slot == nullptr || slot->vehicle_type != v->type) return CMD_ERROR;
				if (!slot->IsUsableByOwner(v->owner)) return CMD_ERROR;
			}
			switch (new_order.GetSlotSubType()) {
				case OSST_RELEASE:
				case OSST_TRY_ACQUIRE:
					break;

				default:
					return CMD_ERROR;
			}
			break;
		}

		case OT_SLOT_GROUP: {
			TraceRestrictSlotGroupID data = new_order.GetDestination().ToSlotGroupID();
			if (data != INVALID_TRACE_RESTRICT_SLOT_GROUP) {
				const TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(data);
				if (sg == nullptr || sg->vehicle_type != v->type) return CMD_ERROR;
				if (!sg->CompanyCanReferenceSlotGroup(v->owner)) return CMD_ERROR;
			}
			switch (new_order.GetSlotGroupSubType()) {
				case OSGST_RELEASE:
					break;

				default:
					return CMD_ERROR;
			}
			break;
		}

		case OT_COUNTER: {
			TraceRestrictCounterID data = new_order.GetDestination().ToCounterID();
			if (data != INVALID_TRACE_RESTRICT_COUNTER_ID) {
				const TraceRestrictCounter *ctr = TraceRestrictCounter::GetIfValid(data);
				if (ctr == nullptr) return CMD_ERROR;
				if (!ctr->IsUsableByOwner(v->owner)) return CMD_ERROR;
			}
			break;
		}

		case OT_LABEL: {
			switch (new_order.GetLabelSubType()) {
				case OLST_TEXT:
					break;

				case OLST_DEPARTURES_VIA:
				case OLST_DEPARTURES_REMOVE_VIA: {
					const BaseStation *st = BaseStation::GetIfValid(new_order.GetDestination().ToStationID());
					if (st == nullptr) return CMD_ERROR;

					if (st->owner != OWNER_NONE) {
						CommandCost ret = CheckInfraUsageAllowed(v->type, st->owner);
						if (ret.Failed()) return ret;
					}
					break;
				}

				case OLST_ERROR:
					switch (new_order.GetLabelError()) {
						case OrderLabelError::Default:
						case OrderLabelError::ParseError:
							break;
						default:
							return CMD_ERROR;
					}
					break;

				default:
					return CMD_ERROR;
			}
			break;
		}

		default: return CMD_ERROR;
	}

	return CommandCost();
}

static CommandCost CmdInsertOrderIntl(DoCommandFlags flags, Vehicle *v, VehicleOrderID sel_ord, const Order &new_order, CmdInsertOrderIntlFlags insert_flags)
{
	CommandCost ret = PreInsertOrderCheck(v, new_order, insert_flags);
	if (ret.Failed()) return ret;

	if (sel_ord == INVALID_VEH_ORDER_ID) sel_ord = v->GetNumOrders(); // Append to end of list

	if (sel_ord > v->GetNumOrders()) return CMD_ERROR;

	/* R4/G1: A decouple order may only follow an order that actually brings the
	 * train to a standstill on a tile where uncoupling is possible (a station or a
	 * depot), never at a waypoint or a conditional jump.
	 * R3R (2026-09-23): the same applies to the R3R couple orders themselves --
	 * a decouple may follow a station, a depot, a previous decouple (the train is
	 * already standing still, so a second split is legal), a WAIT_COUPLE (the
	 * consist waits in place to be coupled) or a GOTO_COUPLE (the train couples
	 * onto a consist standing at its own station/depot). 玩家要求「解挂/连挂命令也
	 * 能放在 解挂/挂接/前去挂接 后面」。GOTO_COUPLE carries its own destination and
	 * WAIT_COUPLE declares "wait here to be coupled", so both may be placed
	 * anywhere. */
	if (new_order.IsType(OT_DECOUPLE)) {
		if (sel_ord == 0) return CMD_ERROR; // Cannot be the first order.
		const Order *prev_order = v->GetOrder(sel_ord - 1);
		if (prev_order == nullptr) return CMD_ERROR;
		if (!prev_order->IsType(OT_GOTO_STATION) && !prev_order->IsType(OT_GOTO_DEPOT) &&
				!prev_order->IsType(OT_DECOUPLE) && !prev_order->IsType(OT_WAIT_COUPLE) &&
				!prev_order->IsType(OT_GOTO_COUPLE)) {
			return CommandCost(STR_ERROR_CAN_T_ADD_ORDER);
		}
	}

	if (v->GetNumOrders() >= MAX_VEH_ORDER_ID) return CommandCost(STR_ERROR_TOO_MANY_ORDERS);
	if (v->GetEffectiveOrders() == nullptr && !OrderList::CanAllocateItem()) return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);

	if (flags.Test(DoCommandFlag::Execute)) {
		InsertOrder(v, Order(new_order), sel_ord);
	}

	CommandCost cost;
	cost.SetResultData(sel_ord);
	return cost;
}

/**
 * R3R (KI-465 修法 D): 遍历"以 \a list 为坐标系的排程索引持有者"全集。
 *
 * 原生只有一张表（Vehicle::orders），共享环就是全集，所以原生代码用
 * `v->FirstShared()` 环遍历就够了。修法 D 把"自己拥有的表"和"当前指向的表"
 * 拆成两张之后，索引的持有者变成三类：
 *   - 环成员：orders == list，且没有在跟别人的表；
 *   - 跟随者：orders != list 但 r3r_follow_orders == list（车组里非控制段的段）；
 *   - 停放者：orders_backup == list（书签上的"自己表进度"，解挂时归还）。
 * 前两类都满足 GetEffectiveOrders() == list，第三类只看书签，所以一次遍历即可。
 *
 * 插入/删除/移动/反转订单时必须一次把这三类全部调整。漏掉环成员或跟随者，
 * ③ 会停在旧坐标并越界（timetable 里解引用空订单）；漏掉停放者，④ 只会在
 * 归还时跳到错误位置。历史 bug（KI-555）就是因为各处自己算集合，算漏了。
 *
 * @param list 被编辑的订单表。
 * @param fn   回调 fn(Vehicle *u, bool live, bool parked)；两种身份可同时成立。
 */
template <typename Fn>
static void R3RForEachOrderListHolder(OrderList *list, Fn &&fn)
{
	if (list == nullptr) return;
	for (Vehicle *u : Vehicle::Iterate()) {
		const bool live = (u->GetEffectiveOrders() == list);
		/* R3R (round 641, KI-877): 修法 D 之后「自己的表」留在 orders 里，借用/
		 * 分配期间 orders_backup 恒为空；因此停放书签的宿主不再只有旧形态的
		 * `orders_backup == list`，还包括 `orders == list`（该表就是它自己的表，
		 * 只是此刻驱动的是别人那张表，书签记的是自己表上的进度）。旧形态两者都算，
		 * 但不能重复触发同一组槽位。 */
		const bool parked = (u->orders_backup == list) || (u->orders == list);
		/* R3R (round 641, KI-877): 分层借用的「悬挂层」—— 池表在耦合借用期间挂起
		 * 在 r3r_pool_orders 上，进度独自停在 r3r_pool_*_index 三个槽位。它既不是
		 * live（有效表是耦合方的表）也不是 orders（自己的表），必须单独维护。 */
		const bool pool = (u->r3r_pool_orders == list);
		if (live || parked || pool) fn(u, live, parked, pool);
	}
}

/** R3R: 所有「表格坐标槽位」在插入后的右移规则统一在这里。 */
static void R3RShiftSlotForInsert(VehicleOrderID &idx, VehicleOrderID at, VehicleOrderID num)
{
	if (idx == INVALID_VEH_ORDER_ID || at > idx) return;
	if ((uint)idx + 1 < (uint)num) idx++;
}

/** R3R: 所有「表格坐标槽位」在删除后的左移规则统一在这里。
 * 删掉的正是指针所指那条时留在原位（等于后一条），越界则钳到表尾。 */
static void R3RShiftSlotForDelete(VehicleOrderID &idx, VehicleOrderID sel, VehicleOrderID num)
{
	if (idx == INVALID_VEH_ORDER_ID) return;
	if (idx > sel) idx--;
	if (idx >= num) idx = (num > 0) ? (VehicleOrderID)(num - 1) : 0;
}

/** R3R (KI-465 修法 D): 往 \a at 位插入一条订单后，右移停放的自己表进度（书签 ④）。
 * round 641: 表长由调用方按被编辑的 \a list 传入（修法 D 下 orders_backup 为空，
 * 规模只能来自 orders），并补上 timetable 槽位。 */
static void R3RAdjustBookmarkForInsert(Vehicle *u, VehicleOrderID at, VehicleOrderID num)
{
	R3RShiftSlotForInsert(u->orders_backup_real_index, at, num);
	R3RShiftSlotForInsert(u->orders_backup_implicit_index, at, num);
	R3RShiftSlotForInsert(u->orders_backup_timetable_index, at, num);
}

/** R3R (KI-465 修法 D): 删掉 \a sel 这一条后，左移停放的自己表进度（书签 ④）。 */
static void R3RAdjustBookmarkForDelete(Vehicle *u, VehicleOrderID sel, VehicleOrderID num)
{
	R3RShiftSlotForDelete(u->orders_backup_real_index, sel, num);
	R3RShiftSlotForDelete(u->orders_backup_implicit_index, sel, num);
	R3RShiftSlotForDelete(u->orders_backup_timetable_index, sel, num);
}

/** R3R (round 641, KI-877): 悬挂池层进度槽（r3r_pool_*_index）的插入调整。 */
static void R3RAdjustPoolSlotsForInsert(Vehicle *u, VehicleOrderID at, VehicleOrderID num)
{
	R3RShiftSlotForInsert(u->r3r_pool_real_index, at, num);
	R3RShiftSlotForInsert(u->r3r_pool_implicit_index, at, num);
	R3RShiftSlotForInsert(u->r3r_pool_timetable_index, at, num);
}

/** R3R (round 641, KI-877): 悬挂池层进度槽（r3r_pool_*_index）的删除调整。 */
static void R3RAdjustPoolSlotsForDelete(Vehicle *u, VehicleOrderID sel, VehicleOrderID num)
{
	R3RShiftSlotForDelete(u->r3r_pool_real_index, sel, num);
	R3RShiftSlotForDelete(u->r3r_pool_implicit_index, sel, num);
	R3RShiftSlotForDelete(u->r3r_pool_timetable_index, sel, num);
}

/**
 * Insert a new order but skip the validation.
 * @param v       The vehicle to insert the order to.
 * @param new_o   The new order.
 * @param sel_ord The position the order should be inserted at.
 */
void InsertOrder(Vehicle *v, Order &&new_o, VehicleOrderID sel_ord)
{
	/* R3R (KI-541): a #OT_GOTO_COUPLE order always carries its closing
	 * #OT_COUPLE_END marker directly behind it. Everything between the two is
	 * the "air" range -- a record of where the segment would run, never a
	 * command, see R3RIsCoupleAirOrder(). */
	const bool add_couple_end = new_o.IsType(OT_GOTO_COUPLE);

	/* Create new order and link in list.
	 * R3R (KI-465 修法 D): 编辑的目标恒为"这列车实际在跑的表"。跟随者自己的表可能为空，
	 * 甚至自己的表根本不存在（orders == nullptr 但 follow 指针非空），此时必须把订单
	 * 插进跟着跑的那张表，而不是造一张玩家看不见的新表。 */
	OrderList *const initial_orders = v->GetEffectiveOrders();
	if (initial_orders == nullptr) {
		v->orders = OrderList::Create(std::move(new_o), v);
	} else {
		initial_orders->InsertOrderAt(std::move(new_o), sel_ord);
	}

	/* R3R (KI-465 修法 D): 索引调整必须覆盖"这张表的全部索引持有者"。
	 * 旧实现只算共享环 + 自己：跟随者(v->orders != eff_orders)不在被跟随表
	 * 的共享环里，同表的**其他**跟随者既不等于 v 也不在环里，于是被漏掉；
	 * 停放书签(orders_backup)更是从来没进过维护范围。现在统一走
	 * R3RForEachOrderListHolder()，见该函数的说明。 */
	OrderList *const eff_orders = v->GetEffectiveOrders();
	Vehicle *const ring_head = (eff_orders != nullptr) ? eff_orders->GetFirstSharedVehicle() : v->FirstShared();
	DeleteOrderWarnings(ring_head != nullptr ? ring_head : v);

	auto adjust_indices = [&](Vehicle *u) {
		if (u->GetEffectiveOrders() != eff_orders) return;

		/* If there is added an order before the current one, we need
		 * to update the selected order. We do not change implicit/real order indices though.
		 * If the new order is between the current implicit order and real order, the implicit order will
		 * later skip the inserted order. */
		if (sel_ord <= u->cur_real_order_index) {
			uint cur = u->cur_real_order_index + 1;
			/* Check if we don't go out of bound */
			if (cur < u->GetNumOrders()) {
				u->cur_real_order_index = cur;
			}
		}
		if (sel_ord == u->cur_implicit_order_index && u->IsGroundVehicle()) {
			/* We are inserting an order just before the current implicit order.
			 * We do not know whether we will reach current implicit or the newly inserted order first.
			 * So, disable creation of implicit orders until we are on track again. */
			u->GetGroundVehicleFlags().Set(GroundVehicleFlag::SuppressImplicitOrders);
		}
		if (sel_ord <= u->cur_implicit_order_index) {
			uint cur = u->cur_implicit_order_index + 1;
			/* Check if we don't go out of bound */
			if (cur < u->GetNumOrders()) {
				u->cur_implicit_order_index = cur;
			}
		}

		if (u->cur_timetable_order_index != INVALID_VEH_ORDER_ID && sel_ord <= u->cur_timetable_order_index) {
			uint cur = u->cur_timetable_order_index + 1;
			/* Check if we don't go out of bound */
			if (cur < u->GetNumOrders()) {
				u->cur_timetable_order_index = cur;
			}
		}

		/* Unbunching data is no longer valid. */
		u->ResetDepotUnbunching();

		/* Update any possible open window of the vehicle */
		InvalidateVehicleOrder(u, INVALID_VEH_ORDER_ID | (sel_ord << 16));
	};

	const VehicleOrderID r3r_insert_num = eff_orders->GetNumOrders();
	R3RForEachOrderListHolder(eff_orders, [&](Vehicle *u, bool live, bool parked, bool pool) {
		if (live) adjust_indices(u);
		if (parked) R3RAdjustBookmarkForInsert(u, sel_ord, r3r_insert_num);
		if (pool) R3RAdjustPoolSlotsForInsert(u, sel_ord, r3r_insert_num);
	});

	/* As we insert an order, the order to skip to will be 'wrong'. */
	VehicleOrderID cur_order_id = 0;
	if (sel_ord + 1 == v->GetNumOrders() && sel_ord > 0) {
		/* Avoid scanning whole order list for inserts at the end. */
		cur_order_id = sel_ord - 1;
	}
	for (Order *order : v->Orders(cur_order_id)) {
		if (order->IsType(OT_CONDITIONAL)) {
			VehicleOrderID order_id = order->GetConditionSkipToOrder();
			if (order_id >= sel_ord) {
				order->SetConditionSkipToOrder(order_id + 1);
			}
			if (order_id == cur_order_id) {
				order->SetConditionSkipToOrder((order_id + 1) % v->GetNumOrders());
			}
		}
		cur_order_id++;
	}

	/* R3R (KI-541): close the air range behind the freshly inserted GOTO_COUPLE.
	 * The marker is inserted behind the new order and all indices at or behind
	 * it are shifted once more, exactly like the main insertion above. */
	if (add_couple_end) {
		OrderList *const couple_list = v->GetEffectiveOrders();
		const VehicleOrderID at = sel_ord + 1;
		Order end_order{};
		end_order.MakeCoupleEnd();
		couple_list->InsertOrderAt(std::move(end_order), at);

		auto adjust_for_marker = [&](Vehicle *u) {
			if (u->GetEffectiveOrders() != couple_list) return;
			if (at <= u->cur_real_order_index && u->cur_real_order_index + 1 < u->GetNumOrders()) u->cur_real_order_index++;
			if (at <= u->cur_implicit_order_index && u->cur_implicit_order_index + 1 < u->GetNumOrders()) u->cur_implicit_order_index++;
			if (u->cur_timetable_order_index != INVALID_VEH_ORDER_ID && at <= u->cur_timetable_order_index && u->cur_timetable_order_index + 1 < u->GetNumOrders()) u->cur_timetable_order_index++;
			u->ResetDepotUnbunching();
			InvalidateVehicleOrder(u, INVALID_VEH_ORDER_ID | (at << 16));
		};
		const VehicleOrderID r3r_marker_num = couple_list->GetNumOrders();
		R3RForEachOrderListHolder(couple_list, [&](Vehicle *u, bool live, bool parked, bool pool) {
			if (live) adjust_for_marker(u);
			if (parked) R3RAdjustBookmarkForInsert(u, at, r3r_marker_num);
			if (pool) R3RAdjustPoolSlotsForInsert(u, at, r3r_marker_num);
		});

		for (Order *order : v->Orders()) {
			if (order->IsType(OT_CONDITIONAL)) {
				const VehicleOrderID order_id = order->GetConditionSkipToOrder();
				if (order_id >= at) order->SetConditionSkipToOrder((order_id + 1) % v->GetNumOrders());
			}
		}
	}

	/* Make sure to rebuild the whole list */
	InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type));
	InvalidateWindowClassesData(WindowClass::DepartureBoard);
}

/**
 * R3R (KI-541): make sure every #OT_GOTO_COUPLE order is closed by an
 * #OT_COUPLE_END marker before the next #OT_GOTO_COUPLE order (or the end of the
 * list). The orders in between are the reference ("air") block of the coupling
 * order, so the marker is normally *not* adjacent to the opening order. Order
 * list edits which do not go through InsertOrder() (moving, removing, re-ordering
 * orders) and loading an old save game can break that invariant, so it is
 * restored here.
 *
 * R3R (KI-654): works on the list itself, so ownerless schedules (schedule pool
 * entries, which have no vehicle and therefore no #GetEffectiveOrders()) are
 * covered too. Previously such a list could get an #OT_GOTO_COUPLE order without
 * any marker, which made R3RIsCoupleAirOrder() classify the *whole* schedule as
 * the reference block -- every row was greyed out and suffixed "(auto-filled)".
 *
 * @param list Order list to check.
 * @param v    Vehicle used for the window invalidation, may be nullptr.
 */
static void R3REnsureCoupleEndOrdersInList(OrderList *list, Vehicle *v)
{
	if (list == nullptr) return;

	for (VehicleOrderID i = 0; i < list->GetNumOrders(); i++) {
		const Order *const order = list->GetOrderAt(i);
		if (order == nullptr || !order->IsType(OT_GOTO_COUPLE)) continue;

		/* The block is closed when the first boundary behind the opening order is
		 * a marker. Requiring an *adjacent* marker here would insert a second one
		 * right behind the opening order as soon as the player edits an order in
		 * the reference block, which would silently turn all reference orders into
		 * live commands again. */
		bool closed = false;
		const VehicleOrderID num = list->GetNumOrders();
		for (VehicleOrderID step = 1; step < num; step++) {
			const Order *const o = list->GetOrderAt((VehicleOrderID)((i + step) % num));
			if (o == nullptr) break;
			if (o->IsType(OT_COUPLE_END)) {
				closed = true;
				break;
			}
			if (o->IsType(OT_GOTO_COUPLE)) break; // This one starts the next block.
		}
		if (closed) continue;

		/* An unclosed block (old save game or a removed marker): close it directly
		 * behind the opening order so the following orders keep their meaning. */
		const VehicleOrderID at = i + 1;
		Order end_order{};
		end_order.MakeCoupleEnd();
		list->InsertOrderAt(std::move(end_order), at);

		const VehicleOrderID r3r_end_num = list->GetNumOrders();
		R3RForEachOrderListHolder(list, [&](Vehicle *u, bool live, bool parked, bool pool) {
			if (live) {
				if (at <= u->cur_real_order_index && u->cur_real_order_index + 1 < u->GetNumOrders()) u->cur_real_order_index++;
				if (at <= u->cur_implicit_order_index && u->cur_implicit_order_index + 1 < u->GetNumOrders()) u->cur_implicit_order_index++;
				if (u->cur_timetable_order_index != INVALID_VEH_ORDER_ID && at <= u->cur_timetable_order_index && u->cur_timetable_order_index + 1 < u->GetNumOrders()) u->cur_timetable_order_index++;
				u->ResetDepotUnbunching();
				InvalidateVehicleOrder(u, INVALID_VEH_ORDER_ID | (at << 16));
			}
			if (parked) R3RAdjustBookmarkForInsert(u, at, r3r_end_num);
			if (pool) R3RAdjustPoolSlotsForInsert(u, at, r3r_end_num);
		});

		const VehicleOrderID new_num = list->GetNumOrders();
		for (Order *order : list->Orders()) {
			if (order->IsType(OT_CONDITIONAL)) {
				const VehicleOrderID order_id = order->GetConditionSkipToOrder();
				if (order_id >= at) order->SetConditionSkipToOrder((order_id + 1) % new_num);
			}
		}

		i++; // Skip the marker which was just inserted.
	}

	if (v != nullptr) {
		InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type));
		InvalidateWindowClassesData(WindowClass::DepartureBoard);
	} else {
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
}

/**
 * R3R (KI-541): vehicle wrapper of #R3REnsureCoupleEndOrdersInList().
 * @param v Vehicle owning (or following) the order list to check.
 */
void R3REnsureCoupleEndOrders(Vehicle *v)
{
	if (v == nullptr) return;
	R3REnsureCoupleEndOrdersInList(v->GetEffectiveOrders(), v);
}

/**
 * Declone an order-list
 * @param *dst delete the orders of this vehicle
 * @param flags execution flags
 * @return The command's costs.
 */
static CommandCost DecloneOrder(Vehicle *dst, DoCommandFlags flags)
{
	if (flags.Test(DoCommandFlag::Execute)) {
		/* Clear scheduled dispatch flag if any */
		if (dst->vehicle_flags.Test(VehicleFlag::ScheduledDispatch)) {
			dst->vehicle_flags.Reset(VehicleFlag::ScheduledDispatch);
		}

		DeleteVehicleOrders(dst);
		InvalidateVehicleOrder(dst, VIWD_REMOVE_ALL_ORDERS);
		InvalidateWindowClassesData(GetWindowClassForVehicleType(dst->type));
		InvalidateWindowClassesData(WindowClass::DepartureBoard);
	}
	return CommandCost();
}

/**
 * Get the first cargoID that points to a valid cargo (usually 0)
 */
static CargoType GetFirstValidCargo()
{
	for (CargoType i{}; i < NUM_CARGO; i++) {
		if (CargoSpec::Get(i)->IsValid()) return i;
	}
	/* No cargos defined -> 'Houston, we have a problem!' */
	NOT_REACHED();
}

/**
 * Delete an order from the orderlist of a vehicle.
 * @param flags operation to perform
 * @param veh_id the ID of the vehicle
 * @param sel_ord the order to delete
 * @return the cost of this operation or an error
 */
CommandCost CmdDeleteOrder(DoCommandFlags flags, VehicleID veh_id, VehicleOrderID sel_ord)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);

	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	/* If we did not select an order, we maybe want to de-clone the orders */
	if (sel_ord >= v->GetNumOrders()) return DecloneOrder(v, flags);

	if (v->GetOrder(sel_ord) == nullptr) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		DeleteOrder(v, sel_ord);
	}
	return CommandCost();
}

/**
 * Cancel the current loading order of the vehicle as the order was deleted.
 * @param v the vehicle
 */
static void CancelLoadingDueToDeletedOrder(Vehicle *v)
{
	if (v->current_order.IsType(OT_LOADING_ADVANCE)) {
		v->vehicle_flags.Set(VehicleFlag::LoadingFinished);
		return;
	}

	assert(v->current_order.IsType(OT_LOADING));
	/* NON-stop flag is misused to see if a train is in a station that is
	 * on its order list or not */
	v->current_order.SetNonStopType(ONSF_STOP_EVERYWHERE);
	/* When full loading, "cancel" that order so the vehicle doesn't
	 * stay indefinitely at this station anymore. */
	if (v->current_order.IsFullLoadOrder()) v->current_order.SetLoadType(OrderLoadType::LoadIfPossible);
}

/**
 * Delete an order but skip the parameter validation.
 * @param v       The vehicle to delete the order from.
 * @param sel_ord The id of the order to be deleted.
 */
void DeleteOrder(Vehicle *v, VehicleOrderID sel_ord)
{
	/* R3R (KI-465 修法 D): 编辑的目标恒为"这列车实际在跑的表"。跟随者自己的表可能是空的，
	 * 甚至根本不存在（orders == nullptr 但 follow 指针非空）。 */
	OrderList *const eff_orders = v->GetEffectiveOrders();
	if (eff_orders == nullptr) return;
	eff_orders->DeleteOrderAt(sel_ord);

	/* R3R (KI-465 修法 D): 索引调整必须覆盖"这张表的全部索引持有者"（环成员 + 跟随者 +
	 * 停放书签），见 R3RForEachOrderListHolder()。旧实现只算环 + 自己，同表的其他跟随者
	 * 被漏掉 —— 它们的 ③ 会停在旧值直到等于新表长，随后 GetOrder(n) 返回 nullptr。 */
	Vehicle *const ring_head = eff_orders->GetFirstSharedVehicle();

	auto adjust_indices = [&](Vehicle *u) {
		if (u->GetEffectiveOrders() != eff_orders) return;

		if (sel_ord == u->cur_real_order_index && u->current_order.IsAnyLoadingType()) {
			CancelLoadingDueToDeletedOrder(u);
		}

		if (sel_ord < u->cur_real_order_index) {
			u->cur_real_order_index--;
		} else if (sel_ord == u->cur_real_order_index) {
			u->UpdateRealOrderIndex();
		}

		if (sel_ord < u->cur_implicit_order_index) {
			u->cur_implicit_order_index--;
		} else if (sel_ord == u->cur_implicit_order_index) {
			/* Make sure the index is valid */
			if (u->cur_implicit_order_index >= u->GetNumOrders()) u->cur_implicit_order_index = 0;

			/* Skip non-implicit orders for the implicit-order-index (e.g. if the current implicit order was deleted */
			while (u->cur_implicit_order_index != u->cur_real_order_index && !u->GetOrder(u->cur_implicit_order_index)->IsType(OT_IMPLICIT)) {
				u->cur_implicit_order_index++;
				if (u->cur_implicit_order_index >= u->GetNumOrders()) u->cur_implicit_order_index = 0;
			}
		}
		/* Unbunching data is no longer valid. */
		u->ResetDepotUnbunching();

		if (u->cur_timetable_order_index != INVALID_VEH_ORDER_ID) {
			if (sel_ord < u->cur_timetable_order_index) {
				u->cur_timetable_order_index--;
			} else if (sel_ord == u->cur_timetable_order_index) {
				u->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
			}
		}

		/* Update any possible open window of the vehicle */
		InvalidateVehicleOrder(u, sel_ord | (INVALID_VEH_ORDER_ID << 16));
	};

	DeleteOrderWarnings(ring_head != nullptr ? ring_head : v);
	const VehicleOrderID r3r_delete_num = eff_orders->GetNumOrders();
	R3RForEachOrderListHolder(eff_orders, [&](Vehicle *u, bool live, bool parked, bool pool) {
		if (live) adjust_indices(u);
		if (parked) R3RAdjustBookmarkForDelete(u, sel_ord, r3r_delete_num);
		if (pool) R3RAdjustPoolSlotsForDelete(u, sel_ord, r3r_delete_num);
	});

	/* As we delete an order, the order to skip to will be 'wrong'. */
	VehicleOrderID cur_order_id = 0;
	for (Order *order : v->Orders()) {
		if (order->IsType(OT_CONDITIONAL)) {
			VehicleOrderID order_id = order->GetConditionSkipToOrder();
			if (order_id >= sel_ord) {
				order_id = std::max(order_id - 1, 0);
			}
			if (order_id == cur_order_id) {
				order_id = (order_id + 1) % v->GetNumOrders();
			}
			order->SetConditionSkipToOrder(order_id);
		}
		cur_order_id++;
	}

	/* R3R (KI-541): "every #OT_GOTO_COUPLE is followed by a #OT_COUPLE_END" has to
	 * survive the edit. Deleting the closing marker therefore re-creates it right
	 * behind the opening one; deleting the opening one leaves the marker behind as
	 * an orphan, which only ever marks itself (see R3RIsCoupleAirOrder()) and is
	 * skipped as a no-op -- the orders of the range then become normal commands,
	 * exactly what the player asked for by removing the coupling command. */
	R3REnsureCoupleEndOrders(v);

	InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type));
	InvalidateWindowClassesData(WindowClass::DepartureBoard);
}

/**
 * Goto order of order-list.
 * @param flags operation to perform
 * @param veh_id The ID of the vehicle which order is skipped
 * @param sel_ord the selected order to which we want to skip
 * @return the cost of this operation or an error
 */
CommandCost CmdSkipToOrder(DoCommandFlags flags, VehicleID veh_id, VehicleOrderID sel_ord)
{
	Vehicle *v = Vehicle::GetIfValid(veh_id);

	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle() || sel_ord == v->cur_implicit_order_index || sel_ord >= v->GetNumOrders() || v->GetNumOrders() < 2) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		if (v->current_order.IsAnyLoadingType()) v->LeaveStation();
		if (v->current_order.IsType(OT_WAITING)) v->HandleWaiting(true);

		if (v->type == VehicleType::Train) {
			for (Train *u = Train::From(v); u != nullptr; u = u->Next()) {
				u->flags.Reset(VehicleRailFlag::BeyondPlatformEnd);
			}
		}

		v->cur_implicit_order_index = v->cur_real_order_index = sel_ord;
		v->UpdateRealOrderIndex();
		v->cur_timetable_order_index = INVALID_VEH_ORDER_ID;

		/* R3R (第 581 轮, 玩家口径 2026-12-11): 手动跳过**不需要**任何特殊处理。
		 *
		 * 提前配对是"两个点"（X 之后 = 点 A、挂接命令之前 = 点 B），停住判据只看车是否
		 * 正站在点 A 上。skip 把 cur_real_order_index 挪到点 A 之后，车自然就不再停在那里，
		 * 会按点 B 的兜底规则一直开到挂接命令前再等 —— 订单上的属性一字不动，
		 * 下一圈跑到 X 时照常生效（"只这次放弃、设置保留"由模型本身保证）。
		 * 反过来，若玩家 skip 回锚点本身，车就仍在点 A 上，继续等锁，同样符合预期。 */

		/* R3R: discard the stale current order (e.g. a skipped GOTO_COUPLE whose
		 * ProcessOrders never advances) so the next ProcessOrders tick loads the
		 * newly selected order and updates the destination + vehicle view window. */
		v->current_order.Free();
		v->SetDestTile(INVALID_TILE);

		/* Unbunching data is no longer valid. */
		v->ResetDepotUnbunching();

		InvalidateVehicleOrder(v, VIWD_MODIFY_ORDERS);

		v->StopSeparation();

		/* We have an aircraft/ship, they have a mini-schedule, so update them all */
		if (v->type == VehicleType::Aircraft || v->type == VehicleType::Ship) DirtyVehicleListWindowForVehicle(v);
	}

	return CommandCost();
}

/**
 * Move an order inside the orderlist
 * @param flags operation to perform
 * @param veh the ID of the vehicle
 * @param moving_order the order to move
 * @param target_order the target order
 * @param count the number of orders to move
 * @return the cost of this operation or an error
 * @note The target order will move one place down in the orderlist
 *  if you move the order upwards else it'll move it one place down
 */
CommandCost CmdMoveOrder(DoCommandFlags flags, VehicleID veh, VehicleOrderID moving_order, VehicleOrderID target_order, uint16_t count)
{
	Vehicle *v = Vehicle::GetIfValid(veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	const VehicleOrderID order_count = v->GetNumOrders();

	/* Don't make senseless movements */
	if (count == 0 || order_count <= 1 || moving_order >= order_count || target_order >= order_count || moving_order == target_order) return CMD_ERROR;

	if (moving_order < target_order) {
		if (target_order < moving_order + count) return CMD_ERROR;
	} else {
		if (moving_order + count > order_count) return CMD_ERROR;
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		/* R3R (KI-465 修法 D): 编辑的目标恒为"这列车实际在跑的表"。 */
		OrderList *const eff_orders = v->GetEffectiveOrders();
		eff_orders->MoveOrders(moving_order, target_order, count);

		/* R3R (KI-465 修法 D): 索引调整覆盖这张表的全部索引持有者（环 + 跟随者 + 停放书签），
		 * 见 R3RForEachOrderListHolder()。 */
		Vehicle *const ring_head = eff_orders->GetFirstSharedVehicle();

		DeleteOrderWarnings(ring_head != nullptr ? ring_head : v);

		auto adjust_order_idx = [&](VehicleOrderID idx) -> VehicleOrderID {
			if (idx >= order_count) return idx;
			if (idx >= moving_order && idx < moving_order + count) return target_order + (idx - moving_order);
			if (idx > moving_order && idx <= target_order) return idx - count;
			if (idx < moving_order && idx >= target_order) return idx + count;
			return idx;
		};

		auto adjust_vehicle = [&](Vehicle *u) {
			/* Update the current order.
			 * There are multiple ways to move orders, which result in cur_implicit_order_index
			 * and cur_real_order_index to not longer make any sense. E.g. moving another
			 * real order between them.
			 *
			 * Basically one could choose to preserve either of them, but not both.
			 * While both ways are suitable in this or that case from a human point of view, neither
			 * of them makes really sense.
			 * However, from an AI point of view, preserving cur_real_order_index is the most
			 * predictable and transparent behaviour.
			 *
			 * With that decision it basically does not matter what we do to cur_implicit_order_index.
			 * If we change orders between the implicit- and real-index, the implicit orders are mostly likely
			 * completely out-dated anyway. So, keep it simple and just keep cur_implicit_order_index as well.
			 * The worst which can happen is that a lot of implicit orders are removed when reaching current_order.
			 */
			u->cur_real_order_index = adjust_order_idx(u->cur_real_order_index);
			u->cur_implicit_order_index = adjust_order_idx(u->cur_implicit_order_index);

			/* Unbunching data is no longer valid. */
			u->ResetDepotUnbunching();


			u->cur_timetable_order_index = INVALID_VEH_ORDER_ID;

			/* R3R: 只调整真正在跑这张表的车；损坏的共享环成员直接跳过。 */
			if (u->GetEffectiveOrders() != eff_orders) return;
			/* Update any possible open window of the vehicle */
			InvalidateVehicleOrderOnMove(u, moving_order, target_order, count);
		};

		R3RForEachOrderListHolder(eff_orders, [&](Vehicle *u, bool live, bool parked, bool pool) {
			if (live) adjust_vehicle(u);
			if (parked) {
				/* R3R (KI-465 修法 D): 停放的自己表进度同样是这张表的坐标系，一起重映射。 */
				u->orders_backup_real_index = adjust_order_idx(u->orders_backup_real_index);
				u->orders_backup_implicit_index = adjust_order_idx(u->orders_backup_implicit_index);
				u->orders_backup_timetable_index = adjust_order_idx(u->orders_backup_timetable_index);
			}
			if (pool) {
				/* R3R (round 641, KI-877): 悬挂池层的进度同样以这张表为坐标系。 */
				u->r3r_pool_real_index = adjust_order_idx(u->r3r_pool_real_index);
				u->r3r_pool_implicit_index = adjust_order_idx(u->r3r_pool_implicit_index);
				u->r3r_pool_timetable_index = adjust_order_idx(u->r3r_pool_timetable_index);
			}
		});

		/* As we move an order, the order to skip to will be 'wrong'. */
		for (Order *order : v->Orders()) {
			if (order->IsType(OT_CONDITIONAL)) {
				order->SetConditionSkipToOrder(adjust_order_idx(order->GetConditionSkipToOrder()));
			}
		}

		/* R3R (KI-541): a move can separate #OT_GOTO_COUPLE from its closing
		 * marker (drag the opening order alone). Repair the pairing first, then
		 * rebuild the list so the greyed-out drawing matches. */
		R3REnsureCoupleEndOrders(v);

		/* Make sure to rebuild the whole list */
		InvalidateWindowClassesData(GetWindowClassForVehicleType(v->type));
		InvalidateWindowClassesData(WindowClass::DepartureBoard);
	}

	return CommandCost();
}

static void AdjustTravelAfterOrderReverse(std::span<Order> orders)
{
	auto is_usable = [](const Order &o) -> bool {
		if (o.HasNoTimetableTimes()) return false;
		if (o.IsType(OT_CONDITIONAL)) return false;
		if (o.IsType(OT_GOTO_DEPOT) && o.GetDepotOrderType().Test(OrderDepotTypeFlag::Service)) return false;
		return true;
	};

	struct TravelInfo {
		TimetableTicks travel_time;
		bool travel_timetabled;
		bool travel_fixed;
		uint16_t max_speed;

		void Read(const Order &o)
		{
			this->travel_time = o.GetTravelTime();
			this->travel_timetabled = o.IsTravelTimetabled();
			this->travel_fixed = o.IsTravelFixed();
			this->max_speed = o.GetMaxSpeed();
		}

		void Write(Order &o) const
		{
			o.SetTravelTime(this->travel_time);
			o.SetTravelTimetabled(this->travel_timetabled);
			o.SetTravelFixed(this->travel_fixed);
			o.SetMaxSpeed(this->max_speed);
		}
	};

	TravelInfo tail_info{};
	const Order *tail = nullptr;
	Order *head = nullptr;
	/* Iterate from tail to head, shuffle travel info by one place in head to tail direction. */
	for (Order &o : std::views::reverse(orders)) {
		if (!is_usable(o)) continue;
		if (tail == nullptr) {
			tail = &o;
			tail_info.Read(o);
		}
		if (head != nullptr) {
			TravelInfo info{};
			info.Read(o);
			info.Write(*head);
		}
		head = &o;
	}
	if (head != nullptr && head != tail) {
		/* tail_info contains that state of tail before it was overwritten, write it to the end head (first usable order). */
		tail_info.Write(*head);
	}
}

/**
 * Reverse an orderlist
 * @param flags operation to perform
 * @param veh the ID of the vehicle
 * @param op operation to perform
 * @return the cost of this operation or an error
 */
CommandCost CmdReverseOrderList(DoCommandFlags flags, VehicleID veh, ReverseOrderOperation op)
{
	Vehicle *v = Vehicle::GetIfValid(veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	switch (op) {
		case ReverseOrderOperation::Reverse: {
			VehicleOrderID order_count = v->GetNumOrders();
			if (order_count < 2) return CMD_ERROR;
			if (flags.Test(DoCommandFlag::Execute)) {
				auto map_order_id = [&](VehicleOrderID idx) -> VehicleOrderID {
					if (idx == INVALID_VEH_ORDER_ID) return idx;
					return (order_count - 1) - idx;
				};

				std::vector<Order> &orders = v->GetEffectiveOrders()->GetOrderVector();
				std::reverse(orders.begin(), orders.end());
				AdjustTravelAfterOrderReverse(orders);

				/* As we move an order, the order to skip to will be 'wrong'. */
				for (Order &order : orders) {
					if (order.IsType(OT_CONDITIONAL)) {
						order.SetConditionSkipToOrder(map_order_id(order.GetConditionSkipToOrder()));
					}
				}

				/* Update all holders of the reversed list.
				 * R3R (KI-465 修法 D): 反转的是 GetEffectiveOrders()（可能是被跟随的表），
				 * 而旧代码从 v->FirstShared() 起步 —— 跟随者身上那是**自己那张闲置表**的环，
				 * 于是调整了错误的列车、并且完全漏掉被跟随表的真正持有者。 */
				OrderList *const eff_orders = v->GetEffectiveOrders();
				Vehicle *const ring_head = eff_orders->GetFirstSharedVehicle();
				DeleteOrderWarnings(ring_head != nullptr ? ring_head : v);
				R3RForEachOrderListHolder(eff_orders, [&](Vehicle *u, bool live, bool parked, bool pool) {
					if (live) {
						u->cur_real_order_index = map_order_id(u->cur_real_order_index);
						u->cur_implicit_order_index = map_order_id(u->cur_implicit_order_index);
						u->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
						u->ResetDepotUnbunching();
						InvalidateVehicleOrder(u, VIWD_REMOVE_ALL_ORDERS); // All orders have moved/been modified, deselect
					}
					if (parked) {
						u->orders_backup_real_index = map_order_id(u->orders_backup_real_index);
						u->orders_backup_implicit_index = map_order_id(u->orders_backup_implicit_index);
						u->orders_backup_timetable_index = map_order_id(u->orders_backup_timetable_index);
					}
					if (pool) {
						u->r3r_pool_real_index = map_order_id(u->r3r_pool_real_index);
						u->r3r_pool_implicit_index = map_order_id(u->r3r_pool_implicit_index);
						u->r3r_pool_timetable_index = map_order_id(u->r3r_pool_timetable_index);
					}
				});
			}
			break;
		}

		case ReverseOrderOperation::AppendReversed: {
			const uint order_count = v->GetNumOrders();
			if (order_count < 3) return CMD_ERROR;
			const uint max_order = order_count - 1;
			if (((order_count * 2) - 2) > MAX_VEH_ORDER_ID) return CommandCost(STR_ERROR_TOO_MANY_ORDERS);
			for (uint i = 0; i < order_count; i++) {
				const Order *o = v->GetOrder(i);
				if (o->IsType(OT_CONDITIONAL)) return CMD_ERROR;
				if (i >= 1 && i < max_order && o->IsType(OT_GOTO_DEPOT) && o->GetDepotActionType() & ODATFB_UNBUNCH) {
					return CommandCost(STR_ERROR_UNBUNCHING_ONLY_ONE_ALLOWED);
				}
			}
			for (uint i = max_order - 1; i >= 1; i--) {
				Order new_order(*v->GetOrder(i));
				CommandCost ret = PreInsertOrderCheck(v, new_order, {CmdInsertOrderIntlFlag::AllowLoadByCargoType, CmdInsertOrderIntlFlag::NoUnbunchChecks});
				if (ret.Failed()) return ret;

				if (flags.Test(DoCommandFlag::Execute)) v->GetEffectiveOrders()->InsertOrderAt(std::move(new_order), v->GetNumOrders());
			}
			if (flags.Test(DoCommandFlag::Execute)) {
				std::vector<Order> &orders = v->GetEffectiveOrders()->GetOrderVector();
				AdjustTravelAfterOrderReverse(std::span<Order>(orders).subspan(order_count));

				/* R3R (KI-465 修法 D): 追加不改变任何已有索引，但整张表多了内容，
				 * 跟随者（不在 v->FirstShared() 环里）同样要刷新 unbunch/窗口。 */
				OrderList *const eff_orders = v->GetEffectiveOrders();
				Vehicle *const ring_head = eff_orders->GetFirstSharedVehicle();
				DeleteOrderWarnings(ring_head != nullptr ? ring_head : v);
				R3RForEachOrderListHolder(eff_orders, [&](Vehicle *u, bool live, bool /*parked*/, bool /*pool*/) {
					if (!live) return;
					u->ResetDepotUnbunching();
					InvalidateVehicleOrder(u, VIWD_MODIFY_ORDERS);
				});
			}
			break;
		}

		default:
			return CMD_ERROR;
	}

	return CommandCost();
}

/**
 * R3R (KI-575): does any vehicle which actually drives the order list of
 * \a v_start already use one of the two other separation mechanisms?
 *
 * The "自动调节班次" marker is an order-list level property, so the mutual
 * exclusion with scheduled dispatch and depot unbunching has to be evaluated
 * for the whole order list, not only for the vehicle the player clicked on -
 * exactly like CmdTimetableSeparation does for the whole timetable.
 *
 * @param v_start Any vehicle of the order list.
 * @return true iff a conflict exists.
 */
static bool R3RSeparationConflictOnOrders(const Vehicle *v_start)
{
	const OrderList *const list = v_start->GetEffectiveOrders();
	if (list == nullptr) return false;
	for (const Vehicle *v2 : Vehicle::Iterate()) {
		if (!v2->IsPrimaryVehicle()) continue;
		if (v2->GetEffectiveOrders() != list) continue;
		if (v2->vehicle_flags.Test(VehicleFlag::ScheduledDispatch) || v2->HasUnbunchingOrder()) return true;
	}
	return false;
}

/**
 * Modify an order in the orderlist of a vehicle.
 * @param flags operation to perform
 * @param veh ID of the vehicle
 * @param sel_ord the selected order (if any). If the last order is given,
 *                the order will be inserted before that one
 *                the maximum vehicle order id is 254.
 * @param mof what data to modify (@see ModifyOrderFlags)
 * @param data the data to modify
 * @param cargo for MOF_CARGO_TYPE_UNLOAD, MOF_CARGO_TYPE_LOAD
 * @param text for MOF_LABEL_TEXT
 * @return the cost of this operation or an error
 */
/**
 * R3R (第 424 轮, KI-607 C-1=R2): the four things CmdModifyOrder actually needs.
 *
 * The whole ModifyOrderFlags whitelist below only ever looks at these four values:
 * the order list itself, the vehicle type, the owning company, and (for the few flags
 * which inspect live vehicle state) the vehicle. A vehicle-owned order list fills all
 * four; an ownerless ("loose") schedule fills `veh == nullptr`.
 *
 * Both callers deliberately share ONE implementation. A second copy of the whitelist
 * would drift and silently reject flags in one of the two windows -- that is exactly
 * the KI-124 defect (a missing `MOF_R3R_YARD` in the whitelist: the UI dropdown did
 * nothing and reported nothing).
 */
struct R3ROrderHost {
	OrderList *list;   ///< Order list being edited, never nullptr.
	VehicleType vtype; ///< Vehicle type the list is built for.
	CompanyID company; ///< Company owning the list.
	Vehicle *veh;      ///< Vehicle running the list, or nullptr for a loose schedule.

	bool IsGroundVehicle() const
	{
		return this->vtype == VehicleType::Train || this->vtype == VehicleType::Road;
	}

	/* The two vehicle flags below have no per-list equivalent. A loose schedule has no
	 * timetable and no scheduled dispatch, so a missing vehicle reads as "not set",
	 * which is the permissive side: the player may arrange orders freely and only
	 * hits the real check once the schedule is handed to a vehicle. */
	bool HasScheduledDispatch() const
	{
		return this->veh != nullptr && this->veh->vehicle_flags.Test(VehicleFlag::ScheduledDispatch);
	}

	bool HasTimetableSeparation() const
	{
		return this->veh != nullptr && this->veh->vehicle_flags.Test(VehicleFlag::TimetableSeparation);
	}

	/* Same predicates as Vehicle::HasFullLoadOrder() / HasConditionalOrder() /
	 * HasUnbunchingOrder() (vehicle.cpp:4201..4236), which only ever walk the order
	 * list and therefore need no vehicle at all. */
	bool HasFullLoadOrder() const
	{
		for (const Order *o : this->list->Orders()) {
			if (o->IsType(OT_GOTO_STATION) && o->IsFullLoadOrder()) return true;
			if (o->IsType(OT_GOTO_STATION) && o->GetLoadType() == OrderLoadType::CargoTypeLoad) {
				for (CargoType cid{}; cid < NUM_CARGO; cid++) {
					if (IsFullLoadOrderLoadType(o->GetCargoLoadType(cid))) return true;
				}
			}
		}
		return false;
	}

	bool HasConditionalOrder() const
	{
		for (const Order *o : this->list->Orders()) {
			if (o->IsType(OT_CONDITIONAL)) return true;
		}
		return false;
	}

	bool HasUnbunchingOrder() const
	{
		for (const Order *o : this->list->Orders()) {
			if (o->IsType(OT_GOTO_DEPOT) && (o->GetDepotActionType() & ODATFB_UNBUNCH)) return true;
		}
		return false;
	}
};

static CommandCost R3RModifyOrderHost(DoCommandFlags flags, R3ROrderHost &host, VehicleOrderID sel_ord, ModifyOrderFlags mof, uint16_t data, CargoType cargo_id, const std::string &text);

CommandCost CmdModifyOrder(DoCommandFlags flags, VehicleID veh, VehicleOrderID sel_ord, ModifyOrderFlags mof, uint16_t data, CargoType cargo_id, const std::string &text)
{
	Vehicle *const v = Vehicle::GetIfValid(veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	R3ROrderHost host;
	host.list = v->GetEffectiveOrders();
	host.vtype = v->type;
	host.company = (v->type == VehicleType::Train) ? R3RGetChainControlOwner(v) : v->owner;
	host.veh = v;
	return R3RModifyOrderHost(flags, host, sel_ord, mof, data, cargo_id, text);
}

/**
 * R3R (第 424 轮): shared body of CmdModifyOrder (vehicle-owned list) and
 * CmdR3RModifyLooseOrder (ownerless schedule). \a host.veh is nullptr in the latter.
 */
static CommandCost R3RModifyOrderHost(DoCommandFlags flags, R3ROrderHost &host, VehicleOrderID sel_ord, ModifyOrderFlags mof, uint16_t data, CargoType cargo_id, const std::string &text)
{
	/* Only used by the flags which genuinely need live vehicle state; every such use
	 * is guarded by `v != nullptr` below. */
	Vehicle *const v = host.veh;

	if (host.list == nullptr) return CMD_ERROR;

	if (mof >= MOF_END) return CMD_ERROR;

	if (mof != MOF_LABEL_TEXT && !text.empty()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(host.company);
	if (ret.Failed()) return ret;

	/* Is it a valid order? */
	if (sel_ord >= host.list->GetNumOrders()) return CMD_ERROR;

	Order *order = host.list->GetOrderAt(sel_ord);
	assert(order != nullptr);
	if (mof == MOF_COLOUR) {
		if (order->GetType() == OT_IMPLICIT) return CMD_ERROR;
	} else {
		switch (order->GetType()) {
			case OT_GOTO_STATION:
				if (mof != MOF_NON_STOP && mof != MOF_STOP_LOCATION && mof != MOF_UNLOAD && mof != MOF_LOAD && mof != MOF_CARGO_TYPE_UNLOAD && mof != MOF_CARGO_TYPE_LOAD && mof != MOF_RV_TRAVEL_DIR && mof != MOF_R3R_YARD && mof != MOF_R3R_STATION_SEPARATION && mof != MOF_R3R_WAIT_DISPATCH && mof != MOF_R3R_STOP_AT_STATION) return CMD_ERROR;
				break;

			case OT_GOTO_DEPOT:
				if (mof != MOF_NON_STOP && mof != MOF_DEPOT_ACTION) return CMD_ERROR;
				break;

			case OT_GOTO_WAYPOINT:
				if (mof != MOF_NON_STOP && mof != MOF_WAYPOINT_FLAGS && mof != MOF_RV_TRAVEL_DIR) return CMD_ERROR;
				break;

			case OT_CONDITIONAL:
				if (mof != MOF_COND_VARIABLE && mof != MOF_COND_COMPARATOR && mof != MOF_COND_VALUE && mof != MOF_COND_VALUE_2 && mof != MOF_COND_VALUE_3 && mof != MOF_COND_VALUE_4 && mof != MOF_COND_DESTINATION && mof != MOF_COND_STATION_ID) return CMD_ERROR;
				break;

			case OT_SLOT:
				if (mof != MOF_SLOT) return CMD_ERROR;
				break;

			case OT_SLOT_GROUP:
				if (mof != MOF_SLOT_GROUP) return CMD_ERROR;
				break;

			case OT_COUNTER:
				if (mof != MOF_COUNTER_ID && mof != MOF_COUNTER_OP && mof != MOF_COUNTER_VALUE) return CMD_ERROR;
				break;

			case OT_LABEL:
				if (order->GetLabelSubType() == OLST_TEXT) {
					if (mof != MOF_LABEL_TEXT) return CMD_ERROR;
				} else if (IsDeparturesOrderLabelSubType(order->GetLabelSubType())) {
					if (mof != MOF_DEPARTURES_SUBTYPE) return CMD_ERROR;
				} else {
					return CMD_ERROR;
				}
				break;

			case OT_DECOUPLE:
				/* R3R (KI-124): every new ModifyOrderFlags must be listed here
				 * or the UI silently fails. */
				if (mof != MOF_DECOUPLE_BOUNDARY) return CMD_ERROR;
				break;

			case OT_GOTO_COUPLE:
				if (mof != MOF_COUPLE_SIDE && mof != MOF_COUPLE_TEMP_GROUP && mof != MOF_COUPLE_PREP_PAIR && mof != MOF_COUPLE_RECOUPLE_RUN) return CMD_ERROR;
				break;

			case OT_WAIT_COUPLE:
				/* R3R (KI-225): a waiting consist may declare which temporary couple
				 * group it can be picked up under (no side to choose). */
				if (mof != MOF_COUPLE_TEMP_GROUP) return CMD_ERROR;
				break;

			default:
				return CMD_ERROR;
		}
	}

	switch (mof) {
		default: NOT_REACHED();

		case MOF_NON_STOP:
			if (!host.IsGroundVehicle()) return CMD_ERROR;
			if (data >= ONSF_END) return CMD_ERROR;
			if ((data & ONSF_NO_STOP_AT_DESTINATION_STATION) && order->IsType(OT_GOTO_DEPOT)) return CMD_ERROR;
			if (data == order->GetNonStopType()) return CommandCost();
			if (_settings_game.order.nonstop_only && !(data & ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS) && host.IsGroundVehicle()) return CMD_ERROR;
			break;

		case MOF_STOP_LOCATION:
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (data >= to_underlying(OrderStopLocation::End)) return CMD_ERROR;
			break;

		case MOF_CARGO_TYPE_UNLOAD:
			if (cargo_id >= NUM_CARGO && cargo_id != INVALID_CARGO) return CMD_ERROR;
			if (data == to_underlying(OrderUnloadType::CargoTypeUnload)) return CMD_ERROR;
			/* FALL THROUGH */
		case MOF_UNLOAD: {
			if (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) return CMD_ERROR;

			OrderUnloadType unload_type = static_cast<OrderUnloadType>(data);
			if (unload_type == order->GetUnloadType()) return CMD_ERROR;

			/* Test for invalid types. */
			switch (unload_type) {
				case OrderUnloadType::UnloadIfPossible:
				case OrderUnloadType::Unload:
				case OrderUnloadType::Transfer:
				case OrderUnloadType::NoUnload:
				case OrderUnloadType::CargoTypeUnload:
					break;

				default: return CMD_ERROR;
			}
			break;
		}

		case MOF_CARGO_TYPE_LOAD:
			if (cargo_id >= NUM_CARGO && cargo_id != INVALID_CARGO) return CMD_ERROR;
			if (data == to_underlying(OrderLoadType::CargoTypeLoad) || data == to_underlying(OrderLoadType::FullLoadAny)) return CMD_ERROR;
			/* FALL THROUGH */
		case MOF_LOAD:
			if (order->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION) return CMD_ERROR;
			if ((data > to_underlying(OrderLoadType::NoLoad) && data != to_underlying(OrderLoadType::CargoTypeLoad)) || data == 1) return CMD_ERROR;
			if (data == to_underlying(order->GetLoadType())) return CommandCost();
			if (IsFullLoadOrderLoadType(static_cast<OrderLoadType>(data)) && host.HasUnbunchingOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_FULL_LOAD);
			break;

		case MOF_DEPOT_ACTION:
			if (data >= DA_END) return CMD_ERROR;

			/* Check if we are allowed to add unbunching. We are always allowed to remove it. */
			if (data == DA_UNBUNCH) {
				/* Only one unbunching order is allowed in a vehicle's orders. If this order already has an unbunching action, no error is needed. */
				if (host.HasUnbunchingOrder() && !(order->GetDepotActionType() & ODATFB_UNBUNCH)) return CommandCost(STR_ERROR_UNBUNCHING_ONLY_ONE_ALLOWED);

				if (host.HasScheduledDispatch()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_SCHED_DISPATCH);
				if (host.HasTimetableSeparation()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_AUTO_SEPARATION);

				/* We don't allow unbunching if the vehicle has a conditional order. */
				if (host.HasConditionalOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_CONDITIONAL);
				/* We don't allow unbunching if the vehicle has a full load order. */
				if (host.HasFullLoadOrder()) return CommandCost(STR_ERROR_UNBUNCHING_NO_UNBUNCHING_FULL_LOAD);
			}
			break;

		case MOF_COND_VARIABLE: {
			OrderConditionVariable cond_variable = static_cast<OrderConditionVariable>(data);
			if (cond_variable >= OrderConditionVariable::End) return CMD_ERROR;
			if ((cond_variable == OrderConditionVariable::FreePlatforms || cond_variable == OrderConditionVariable::DrivingBackwards) && host.vtype != VehicleType::Train) return CMD_ERROR;
			break;
		}

		case MOF_COND_COMPARATOR: {
			OrderConditionComparator occ = static_cast<OrderConditionComparator>(data);
			if (occ >= OrderConditionComparator::End) return CMD_ERROR;
			switch (order->GetConditionVariable()) {
				case OrderConditionVariable::Unconditionally:
				case OrderConditionVariable::Percent:
					return CMD_ERROR;

				case OrderConditionVariable::RequiresService:
				case OrderConditionVariable::CargoAcceptance:
				case OrderConditionVariable::CargoWaiting:
				case OrderConditionVariable::DispatchSlot:
				case OrderConditionVariable::DrivingBackwards:
					if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;

				case OrderConditionVariable::SlotOccupancy:
					if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse && occ != OrderConditionComparator::Equal && occ != OrderConditionComparator::NotEqual) return CMD_ERROR;
					break;

				case OrderConditionVariable::VehicleInSlot: {
					if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse && occ != OrderConditionComparator::Equal && occ != OrderConditionComparator::NotEqual) return CMD_ERROR;
					const TraceRestrictSlot *slot = TraceRestrictSlot::GetIfValid(order->GetXData());
					if (slot != nullptr && slot->vehicle_type != host.vtype) return CMD_ERROR;
					break;
				}

				case OrderConditionVariable::VehicleInSlotGroup: {
					if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) return CMD_ERROR;
					const TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(order->GetXData());
					if (sg != nullptr && sg->vehicle_type != host.vtype) return CMD_ERROR;
					break;
				}

				case OrderConditionVariable::Timetable:
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse || occ == OrderConditionComparator::Equal || occ == OrderConditionComparator::NotEqual) return CMD_ERROR;
					break;

				default:
					if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) return CMD_ERROR;
					break;
			}
			break;
		}

		case MOF_COND_VALUE:
			switch (order->GetConditionVariable()) {
				case OrderConditionVariable::Unconditionally:
				case OrderConditionVariable::RequiresService:
				case OrderConditionVariable::DrivingBackwards:
					return CMD_ERROR;

				case OrderConditionVariable::LoadPercentage:
				case OrderConditionVariable::Reliability:
				case OrderConditionVariable::MaxReliability:
				case OrderConditionVariable::Percent:
				case OrderConditionVariable::CargoLoadPercentage:
					if (data > 100) return CMD_ERROR;
					break;

				case OrderConditionVariable::SlotOccupancy: {
					if (data != INVALID_TRACE_RESTRICT_SLOT_ID) {
						const TraceRestrictSlot *trslot = TraceRestrictSlot::GetIfValid(data);
						if (trslot == nullptr) return CMD_ERROR;
						if (!trslot->IsUsableByOwner(host.company)) return CMD_ERROR;
					}
					break;
				}

				case OrderConditionVariable::VehicleInSlot:
					if (data != INVALID_TRACE_RESTRICT_SLOT_ID) {
						const TraceRestrictSlot *trslot = TraceRestrictSlot::GetIfValid(data);
						if (trslot == nullptr) return CMD_ERROR;
						if (trslot->vehicle_type != host.vtype) return CMD_ERROR;
						if (!trslot->IsUsableByOwner(host.company)) return CMD_ERROR;
					}
					break;

				case OrderConditionVariable::VehicleInSlotGroup:
					if (data != INVALID_TRACE_RESTRICT_SLOT_GROUP) {
						const TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(data);
						if (sg == nullptr || sg->vehicle_type != host.vtype) return CMD_ERROR;
						if (!sg->CompanyCanReferenceSlotGroup(host.company)) return CMD_ERROR;
					}
					break;

				case OrderConditionVariable::CargoAcceptance:
				case OrderConditionVariable::CargoWaiting:
					if (!(data < NUM_CARGO && CargoSpec::Get(data)->IsValid())) return CMD_ERROR;
					break;

				case OrderConditionVariable::CargoWaitingAmount:
				case OrderConditionVariable::CargoWaitingAmountPercentage:
				case OrderConditionVariable::CounterValue:
				case OrderConditionVariable::TimeDate:
				case OrderConditionVariable::Timetable:
					break;

				case OrderConditionVariable::DispatchSlot: {
					uint submode = GB(data, ODCB_SRC_START, ODCB_SRC_COUNT);
					if (submode < ODCS_BEGIN || submode >= ODCS_END) return CMD_ERROR;
					break;
				}

				default:
					if (data > 2047) return CMD_ERROR;
					break;
			}
			break;

		case MOF_COND_VALUE_2:
			switch (order->GetConditionVariable()) {
				case OrderConditionVariable::CargoLoadPercentage:
				case OrderConditionVariable::CargoWaitingAmount:
				case OrderConditionVariable::CargoWaitingAmountPercentage:
					if (!(data < NUM_CARGO && CargoSpec::Get(data)->IsValid())) return CMD_ERROR;
					break;

				case OrderConditionVariable::CounterValue:
					if (data != INVALID_TRACE_RESTRICT_COUNTER_ID) {
						const TraceRestrictCounter *ctr = TraceRestrictCounter::GetIfValid(data);
						if (ctr == nullptr) return CMD_ERROR;
						if (!ctr->IsUsableByOwner(host.company)) return CMD_ERROR;
					}
					break;

				case OrderConditionVariable::TimeDate:
					if (data >= TRTDVF_END) return CMD_ERROR;
					break;

				case OrderConditionVariable::Timetable:
					if (data >= OTCM_END) return CMD_ERROR;
					break;

				case OrderConditionVariable::DispatchSlot:
					if (data != UINT16_MAX && data >= host.list->GetScheduledDispatchScheduleCount()) {
						return CMD_ERROR;
					}
					break;

				default:
					return CMD_ERROR;
			}
			break;

		case MOF_COND_VALUE_3:
			switch (order->GetConditionVariable()) {
				case OrderConditionVariable::CargoWaitingAmount:
				case OrderConditionVariable::CargoWaitingAmountPercentage:
					if (!(data == ORDER_NO_VIA_STATION || Station::GetIfValid(data) != nullptr)) return CMD_ERROR;
					if (order->GetConditionStationID() == data) return CMD_ERROR;
					break;

				case OrderConditionVariable::DispatchSlot: {
					if (GB(order->GetConditionValue(), ODCB_MODE_START, ODCB_MODE_COUNT) != OCDM_ROUTE_ID) return CMD_ERROR;
					if (data >= 0x100) return CMD_ERROR;
					break;
				}

				default:
					return CMD_ERROR;
			}
			break;

		case MOF_COND_VALUE_4:
			switch (order->GetConditionVariable()) {
				case OrderConditionVariable::CargoWaitingAmountPercentage:
					if (data > 1) return CMD_ERROR;
					break;

				default:
					return CMD_ERROR;
			}
			break;

		case MOF_COND_STATION_ID:
			if (ConditionVariableHasStationID(order->GetConditionVariable())) {
				if (Station::GetIfValid(data) == nullptr) return CMD_ERROR;
			} else {
				return CMD_ERROR;
			}
			break;

		case MOF_COND_DESTINATION:
			if (data >= host.list->GetNumOrders() || data == sel_ord) return CMD_ERROR;
			break;

		case MOF_WAYPOINT_FLAGS:
			if (data != (data & OrderWaypointFlags(OrderWaypointFlag::Reverse).base())) return CMD_ERROR;
			break;

		case MOF_SLOT:
			if (data != INVALID_TRACE_RESTRICT_SLOT_ID) {
				const TraceRestrictSlot *slot = TraceRestrictSlot::GetIfValid(data);
				if (slot == nullptr || slot->vehicle_type != host.vtype) return CMD_ERROR;
				if (!slot->IsUsableByOwner(host.company)) return CMD_ERROR;
			}
			break;

		case MOF_SLOT_GROUP:
			if (data != INVALID_TRACE_RESTRICT_SLOT_GROUP) {
				const TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(data);
				if (sg == nullptr || sg->vehicle_type != host.vtype) return CMD_ERROR;
				if (!sg->CompanyCanReferenceSlotGroup(host.company)) return CMD_ERROR;
			}
			break;

		case MOF_RV_TRAVEL_DIR:
			if (host.vtype != VehicleType::Road) return CMD_ERROR;
			if (data >= to_underlying(DiagDirection::End) && data != to_underlying(DiagDirection::Invalid)) return CMD_ERROR;
			break;

		case MOF_COUNTER_ID:
			if (data != INVALID_TRACE_RESTRICT_COUNTER_ID) {
				const TraceRestrictCounter *ctr = TraceRestrictCounter::GetIfValid(data);
				if (ctr == nullptr) return CMD_ERROR;
				if (!ctr->IsUsableByOwner(host.company)) return CMD_ERROR;
			}
			break;

		case MOF_COUNTER_OP:
			if (data != TRCCOF_INCREASE && data != TRCCOF_DECREASE && data != TRCCOF_SET) {
				return CMD_ERROR;
			}
			break;

		case MOF_COUNTER_VALUE:
			break;

		case MOF_COLOUR:
			if (data >= to_underlying(Colours::End) && data != to_underlying(Colours::Invalid)) {
				return CMD_ERROR;
			}
			break;

		case MOF_LABEL_TEXT:
			break;

		case MOF_DEPARTURES_SUBTYPE:
			if (!IsDeparturesOrderLabelSubType(static_cast<OrderLabelSubType>(data))) {
				return CMD_ERROR;
			}
			break;

		case MOF_DECOUPLE_BOUNDARY:
			if (!order->IsType(OT_DECOUPLE)) return CMD_ERROR;
			if (static_cast<DecoupleBoundaryMode>(GB(data, 8, 8)) >= DecoupleBoundaryMode::End) return CMD_ERROR;
			if (GB(data, 0, 8) > 63) return CMD_ERROR;
			break;

		case MOF_R3R_YARD: {
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (data > Station::R3R_MAX_YARDS) return CMD_ERROR;
			/* The yard must actually exist at the destination station. */
			const Station *st = Station::GetIfValid(order->GetDestination().ToStationID());
			if (st != nullptr && data > st->R3RNumYards()) return CMD_ERROR;
			break;
		}

		case MOF_COUPLE_SIDE:
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_COUPLE)) return CMD_ERROR;
			if (data >= OCS_END) return CMD_ERROR;
			break;

		case MOF_COUPLE_TEMP_GROUP: {
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			/* R3R (KI-225): valid on a coupling order (the consist looks for the
			 * group) and on a waiting order (the parked consist offers itself to
			 * that group). */
			if (!order->IsType(OT_GOTO_COUPLE) && !order->IsType(OT_WAIT_COUPLE)) return CMD_ERROR;
			/* R3R: data is the couple group ID + 1, 0 = join no group. A named
			 * group must exist and be visible to the owner of the order. */
			if (data != 0) {
				const CoupleGroup *cg = CoupleGroup::GetIfValid(CoupleGroupID(static_cast<uint16_t>(data - 1)));
				if (cg == nullptr) return CMD_ERROR;
				if (!R3RCoupleGroupIsVisibleTo(cg, host.company)) return CMD_ERROR;
			}
			break;
		}

		case MOF_COUPLE_PREP_PAIR: {
			/* R3R (第 581 轮): "在命令 X 完成后等待并尝试配对" 属性。data = X + 1，
			 * 0 = 清除。属性挂在挂接命令自己身上（玩家 C6），锚点命令行只显示提示文本。
			 * 车库型挂接不支持（D6）；锚点类型与区间禁则由 R3RCouplePrepAnchorValid()
			 * 一次判完（D4 + E2）。 */
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_COUPLE)) return CMD_ERROR;
			if (order->GetCoupleIsDepot()) return CMD_ERROR;
			if (data != 0) {
				if (host.list == nullptr) return CMD_ERROR;
				if (!R3RCouplePrepAnchorValid(host.list, sel_ord, static_cast<VehicleOrderID>(data - 1))) return CMD_ERROR;
			}
			break;
		}

		case MOF_COUPLE_RECOUPLE_RUN: {
			/* R3R (第 619 轮): 「与被挂列车重连运行」属性（只对执行挂接命令的主动方
			 * 生效，天然挂在 OT_GOTO_COUPLE 本身上）。data = 0/1。 */
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_COUPLE)) return CMD_ERROR;
			if (data > 1) return CMD_ERROR;
			break;
		}

		case MOF_R3R_STATION_SEPARATION: {
			/* R3R (KI-575): the marker on a GOTO_STATION order turns the
			 * "auto separation" on for the whole order list that contains it.
			 * It is an order-list level property, so it must stay mutually
			 * exclusive with the other two separation mechanisms. */
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (data > 1) return CMD_ERROR;
			/* R3R (第 424 轮): an ownerless schedule has no live vehicle to carry the
			 * dispatch/separation flags, so only the in-list conflict (unbunching)
			 * can fire for it. */
			if (data != 0) {
				if (v != nullptr ? R3RSeparationConflictOnOrders(v) : host.HasUnbunchingOrder()) {
					return CommandCost(STR_ERROR_SEPARATION_MUTUALLY_EXCLUSIVE);
				}
			}
			break;
		}

		case MOF_R3R_WAIT_DISPATCH: {
			/* R3R (第 416 轮): 「等待分配」标记落在 GOTO_STATION 命令上。列车停到
			 * 该站、该站所在场的调度池还有空坑位时，领取一份池里的表接着跑。 */
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (data > 1) return CMD_ERROR;
			break;
		}

		case MOF_R3R_STOP_AT_STATION: {
			/* R3R (第 455 轮, KI-648 / B-455-1=①'): 「到达后停止」标记落在
			 * GOTO_STATION 命令上。列车进站停稳后不装卸、不推进排程，被置为
			 * 「已停止」，需玩家手动启动才继续。与另外两个同下拉框的三选一
			 * 标记互斥，互斥关系的维持放在 GUI 层（一次点击同时写三个标记）。 */
			if (host.vtype != VehicleType::Train) return CMD_ERROR;
			if (!order->IsType(OT_GOTO_STATION)) return CMD_ERROR;
			if (data > 1) return CMD_ERROR;
			break;
		}
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		switch (mof) {
			case MOF_NON_STOP:
				order->SetNonStopType((OrderNonStopFlags)data);
				if ((data & ONSF_NO_STOP_AT_DESTINATION_STATION) && order->IsType(OT_GOTO_STATION)) {
					order->SetRefit(CARGO_NO_REFIT);
					order->SetLoadType(OrderLoadType::LoadIfPossible);
					order->SetUnloadType(OrderUnloadType::UnloadIfPossible);
					/* R3R (第 424 轮): a loose schedule has no timetable, so there is
					 * nothing to clear; only a live vehicle can carry timetable data. */
					if (v != nullptr) {
						if (order->IsWaitTimetabled() || order->GetWaitTime() > 0) {
							Command<Commands::ChangeTimetable>::Do(flags, v->index, sel_ord, MTF_WAIT_TIME, 0, ModifyTimetableCtrlFlag::ClearField);
						}
						if (order->IsScheduledDispatchOrder(false)) {
							Command<Commands::ChangeTimetable>::Do(flags, v->index, sel_ord, MTF_ASSIGN_SCHEDULE, -1, {});
						}
					}
				}
				break;

			case MOF_STOP_LOCATION:
				order->SetStopLocation(static_cast<OrderStopLocation>(data));
				break;

			case MOF_UNLOAD:
				order->SetUnloadType(static_cast<OrderUnloadType>(data));
				break;

			case MOF_CARGO_TYPE_UNLOAD:
				if (cargo_id == INVALID_CARGO) {
					for (CargoType i{}; i < NUM_CARGO; i++) {
						order->SetUnloadType(static_cast<OrderUnloadType>(data), i);
					}
				} else {
					order->SetUnloadType(static_cast<OrderUnloadType>(data), cargo_id);
				}
				break;

			case MOF_LOAD:
				order->SetLoadType(static_cast<OrderLoadType>(data));
				if (static_cast<OrderLoadType>(data) == OrderLoadType::NoLoad) order->SetRefit(CARGO_NO_REFIT);
				break;

			case MOF_CARGO_TYPE_LOAD:
				if (cargo_id == INVALID_CARGO) {
					for (CargoType i{}; i < NUM_CARGO; i++) {
						order->SetLoadType(static_cast<OrderLoadType>(data), i);
					}
				} else {
					order->SetLoadType(static_cast<OrderLoadType>(data), cargo_id);
				}
				break;

			case MOF_DEPOT_ACTION: {
				OrderDepotActionFlags base_order_action_type = order->GetDepotActionType() & ~(ODATFB_HALT | ODATFB_SELL | ODATFB_UNBUNCH);
				switch (data) {
					case DA_ALWAYS_GO:
						order->SetDepotOrderType(OrderDepotTypeFlags{order->GetDepotOrderType()}.Reset(OrderDepotTypeFlag::Service));
						order->SetDepotActionType((OrderDepotActionFlags)(base_order_action_type));
						break;

					case DA_SERVICE:
						order->SetDepotOrderType(OrderDepotTypeFlags{order->GetDepotOrderType()}.Set(OrderDepotTypeFlag::Service));
						order->SetDepotActionType((OrderDepotActionFlags)(base_order_action_type));
						order->SetRefit(CARGO_NO_REFIT);
						break;

					case DA_STOP:
						order->SetDepotOrderType(OrderDepotTypeFlags{order->GetDepotOrderType()}.Reset(OrderDepotTypeFlag::Service));
						order->SetDepotActionType((OrderDepotActionFlags)(base_order_action_type | ODATFB_HALT));
						order->SetRefit(CARGO_NO_REFIT);
						break;

					case DA_SELL:
						order->SetDepotOrderType(OrderDepotTypeFlags{order->GetDepotOrderType()}.Reset(OrderDepotTypeFlag::Service));
						order->SetDepotActionType((OrderDepotActionFlags)(base_order_action_type | ODATFB_HALT | ODATFB_SELL));
						order->SetRefit(CARGO_NO_REFIT);
						break;

					case DA_UNBUNCH:
						order->SetDepotOrderType(OrderDepotTypeFlags{order->GetDepotOrderType()}.Reset(OrderDepotTypeFlag::Service));
						order->SetDepotActionType((OrderDepotActionFlags)(base_order_action_type | ODATFB_UNBUNCH));
						break;

					default:
						NOT_REACHED();
				}
				break;
			}

			case MOF_DECOUPLE_BOUNDARY: {
				order->SetDecoupleBoundary(static_cast<DecoupleBoundaryMode>(GB(data, 8, 8)), GB(data, 0, 8));
				break;
			}

			case MOF_R3R_YARD:
				order->SetR3RYard(data);
				break;

			case MOF_COUPLE_SIDE:
				order->SetCoupleSide(static_cast<OrderCoupleSide>(data));
				break;

			case MOF_COUPLE_TEMP_GROUP:
				order->SetCoupleTempGroup(data == 0 ? INVALID_COUPLE_GROUP : CoupleGroupID(static_cast<uint16_t>(data - 1)));
				break;

			case MOF_COUPLE_PREP_PAIR:
				/* R3R (第 581 轮): set / clear the "prepare pairing after order X"
				 * attribute. The validity was already enforced above; the whole list is
				 * re-validated so a stale anchor on another order cannot survive either. */
				order->SetCouplePrepAnchor(data == 0 ? INVALID_VEH_ORDER_ID : static_cast<VehicleOrderID>(data - 1));
				R3RRecalcCouplePrepAnchors(host.list);
				if (v != nullptr) InvalidateVehicleOrder(v, VIWD_MODIFY_ORDERS);
				break;

			case MOF_COUPLE_RECOUPLE_RUN:
				/* R3R (第 619 轮): toggle 「与被挂列车重连运行」. Turning it off makes the
				 * filled orders inside the range air placeholders again (they drop out of
				 * the cargo flow table via R3RIsCoupleRecoupleRunOrder()). */
				order->SetCoupleRecoupleRun(data != 0);
				if (v != nullptr) InvalidateVehicleOrder(v, VIWD_MODIFY_ORDERS);
				break;

			case MOF_R3R_STATION_SEPARATION: {
				/* R3R (KI-575): the marker lives on the order (i.e. on the order
				 * list), so switching it affects every vehicle which drives this
				 * list - followers of a control segment included.  Clearing
				 * #VehicleFlag::SeparationActive makes every one of them re-enter
				 * the separation state machine at its next station call, which is
				 * what turning the marker on has to do; turning it off stops the
				 * alignment because the state machine is gated on the marker. */
				order->SetR3RStationSeparation(data != 0);
				for (Vehicle *v2 : Vehicle::Iterate()) {
					if (!v2->IsPrimaryVehicle()) continue;
					if (v2->GetEffectiveOrders() != host.list) continue;
					v2->vehicle_flags.Reset(VehicleFlag::SeparationActive);
				}
				/* R3R (第 424 轮): no live vehicle == a loose schedule, which has no
				 * timetable window to refresh. */
				if (v != nullptr) SetTimetableWindowsDirty(v, STWDF_ORDERS);
				break;
			}

			case MOF_R3R_WAIT_DISPATCH: {
				/* R3R (第 416 轮): 纯标记，不牵动其它车的状态；清掉时若列车正在
				 * 借用池表（r3r_follow_pool）不打断，那一轮跑完自然归还。 */
				order->SetR3RWaitDispatch(data != 0);
				if (v != nullptr) SetTimetableWindowsDirty(v, STWDF_ORDERS);
				break;
			}

			case MOF_R3R_STOP_AT_STATION: {
				/* R3R (第 455 轮): 纯标记，落地行为在 TrainEnterStation（进站即停、
				 * 不装卸、排程不推进）与 TrainLocoHandler 的 OT_LEAVESTATION 分支
				 * （玩家停止时保持"待离开"不推进）。 */
				order->SetR3RStopAtStation(data != 0);
				if (v != nullptr) SetTimetableWindowsDirty(v, STWDF_ORDERS);
				break;
			}

			case MOF_COND_VARIABLE: {
				/* Check whether old conditional variable had a cargo as value */
				const OrderConditionVariable old_condition = order->GetConditionVariable();
				const OrderConditionVariable new_condition = (OrderConditionVariable)data;
				bool old_var_was_cargo = (order->GetConditionVariable() == OrderConditionVariable::CargoAcceptance || order->GetConditionVariable() == OrderConditionVariable::CargoWaiting
						|| order->GetConditionVariable() == OrderConditionVariable::CargoLoadPercentage || order->GetConditionVariable() == OrderConditionVariable::CargoWaitingAmount
						|| order->GetConditionVariable() == OrderConditionVariable::CargoWaitingAmountPercentage);
				bool old_var_was_slot = (order->GetConditionVariable() == OrderConditionVariable::SlotOccupancy || order->GetConditionVariable() == OrderConditionVariable::VehicleInSlot);
				bool old_var_was_slot_group = (order->GetConditionVariable() == OrderConditionVariable::VehicleInSlotGroup);
				bool old_var_was_counter = (order->GetConditionVariable() == OrderConditionVariable::CounterValue);
				bool old_var_was_time = (order->GetConditionVariable() == OrderConditionVariable::TimeDate);
				bool old_var_was_tt = (order->GetConditionVariable() == OrderConditionVariable::Timetable);

				order->SetConditionVariable(new_condition);

				if (ConditionVariableHasStationID(new_condition) && !ConditionVariableHasStationID(old_condition)) {
					order->SetConditionStationID(StationID::Invalid());
				}
				OrderConditionComparator occ = order->GetConditionComparator();
				switch (new_condition) {
					case OrderConditionVariable::Unconditionally:
						order->SetConditionComparator(OrderConditionComparator::Equal);
						order->SetConditionValue(0);
						break;

					case OrderConditionVariable::SlotOccupancy:
					case OrderConditionVariable::VehicleInSlot:
						if (!old_var_was_slot) {
							order->GetXDataRef() = INVALID_TRACE_RESTRICT_SLOT_ID.base();
						} else if (order->GetConditionVariable() == OrderConditionVariable::VehicleInSlot && order->GetXData() != INVALID_TRACE_RESTRICT_SLOT_ID && TraceRestrictSlot::Get(order->GetXData())->vehicle_type != host.vtype) {
							order->GetXDataRef() = INVALID_TRACE_RESTRICT_SLOT_ID.base();
						}
						if (old_condition != order->GetConditionVariable()) order->SetConditionComparator(OrderConditionComparator::IsTrue);
						break;

					case OrderConditionVariable::VehicleInSlotGroup:
						if (!old_var_was_slot_group) {
							order->GetXDataRef() = INVALID_TRACE_RESTRICT_SLOT_GROUP.base();
						}
						if (old_condition != order->GetConditionVariable()) order->SetConditionComparator(OrderConditionComparator::IsTrue);
						break;

					case OrderConditionVariable::CounterValue:
						if (!old_var_was_counter) order->GetXDataRef() = INVALID_TRACE_RESTRICT_COUNTER_ID.base() << 16;
						if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::Equal);
						break;

					case OrderConditionVariable::TimeDate:
						if (!old_var_was_time) {
							order->SetConditionValue(0);
							order->GetXDataRef() = 0;
						}
						if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::Equal);
						break;

					case OrderConditionVariable::Timetable:
						if (!old_var_was_tt) {
							order->SetConditionValue(0);
							order->GetXDataRef() = 0;
						}
						if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse || occ == OrderConditionComparator::Equal || occ == OrderConditionComparator::NotEqual) order->SetConditionComparator(OrderConditionComparator::LessThan);
						break;

					case OrderConditionVariable::CargoAcceptance:
					case OrderConditionVariable::CargoWaiting:
						if (!old_var_was_cargo) order->SetConditionValue((uint16_t) GetFirstValidCargo());
						if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::IsTrue);
						break;
					case OrderConditionVariable::CargoLoadPercentage:
						if (!old_var_was_cargo) order->SetConditionValue((uint16_t) GetFirstValidCargo());
						order->GetXDataRef() = 0;
						order->SetConditionComparator(OrderConditionComparator::Equal);
						break;
					case OrderConditionVariable::CargoWaitingAmount:
					case OrderConditionVariable::CargoWaitingAmountPercentage:
						if (!old_var_was_cargo) order->SetConditionValue((uint16_t) GetFirstValidCargo());
						if (!ConditionVariableTestsCargoWaitingAmount(old_condition)) order->ClearConditionViaStation();
						order->SetXDataLow(0);
						order->SetXData2High(0);
						order->SetConditionComparator(OrderConditionComparator::Equal);
						break;
					case OrderConditionVariable::RequiresService:
					case OrderConditionVariable::DrivingBackwards:
						if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::IsTrue);
						order->SetConditionValue(0);
						break;
					case OrderConditionVariable::DispatchSlot:
						if (occ != OrderConditionComparator::IsTrue && occ != OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::IsTrue);
						order->SetConditionValue(ODCS_VEH << ODCB_SRC_START);
						order->GetXDataRef() = UINT16_MAX;
						break;

					case OrderConditionVariable::Percent:
						order->SetConditionComparator(OrderConditionComparator::Equal);
						/* FALL THROUGH */
					case OrderConditionVariable::LoadPercentage:
					case OrderConditionVariable::Reliability:
					case OrderConditionVariable::MaxReliability:
						if (order->GetConditionValue() > 100) order->SetConditionValue(100);
						[[fallthrough]];

					default:
						if (old_var_was_cargo || old_var_was_slot || old_var_was_counter || old_var_was_time || old_var_was_tt) order->SetConditionValue(0);
						if (occ == OrderConditionComparator::IsTrue || occ == OrderConditionComparator::IsFalse) order->SetConditionComparator(OrderConditionComparator::Equal);
						break;
				}
				break;
			}

			case MOF_COND_COMPARATOR:
				order->SetConditionComparator((OrderConditionComparator)data);
				break;

			case MOF_COND_VALUE:
				switch (order->GetConditionVariable()) {
					case OrderConditionVariable::SlotOccupancy:
					case OrderConditionVariable::CargoLoadPercentage:
					case OrderConditionVariable::TimeDate:
					case OrderConditionVariable::Timetable:
						order->GetXDataRef() = data;
						break;

					case OrderConditionVariable::VehicleInSlot:
						order->GetXDataRef() = data;
						if (data != INVALID_TRACE_RESTRICT_SLOT_ID && TraceRestrictSlot::Get(data)->vehicle_type != host.vtype) {
							if (order->GetConditionComparator() == OrderConditionComparator::Equal) order->SetConditionComparator(OrderConditionComparator::IsTrue);
							if (order->GetConditionComparator() == OrderConditionComparator::NotEqual) order->SetConditionComparator(OrderConditionComparator::IsFalse);
						}
						break;

					case OrderConditionVariable::VehicleInSlotGroup:
						order->GetXDataRef() = data;
						break;

					case OrderConditionVariable::CargoWaitingAmount:
					case OrderConditionVariable::CargoWaitingAmountPercentage:
					case OrderConditionVariable::CounterValue:
						order->SetXDataLow(data);
						break;

					case OrderConditionVariable::DispatchSlot:
						order->SetConditionValue(data);
						if (GB(data, ODCB_MODE_START, ODCB_MODE_COUNT) != OCDM_ROUTE_ID && order->GetXData2Low() != 0) {
							/* Clear any route ID when changing mode */
							order->SetXData2Low(0);
						}
						break;

					default:
						order->SetConditionValue(data);
						break;
				}
				break;

			case MOF_COND_VALUE_2:
				switch (order->GetConditionVariable()) {
					case OrderConditionVariable::CounterValue:
						order->SetXDataHigh(data);
						break;

					case OrderConditionVariable::DispatchSlot:
						order->SetConditionDispatchScheduleID(data);
						if (GB(order->GetConditionValue(), ODCB_MODE_START, ODCB_MODE_COUNT) == OCDM_ROUTE_ID && order->GetXData2Low() != 0) {
							/* Clear any route ID when changing schedule */
							order->SetXData2Low(0);
						}
						break;

					default:
						order->SetConditionValue(data);
						break;
				}
				break;

			case MOF_COND_VALUE_3:
				switch (order->GetConditionVariable()) {
					case OrderConditionVariable::CargoWaitingAmount:
					case OrderConditionVariable::CargoWaitingAmountPercentage:
						order->SetConditionViaStationID(StationID(data));
						break;

					case OrderConditionVariable::DispatchSlot:
						order->SetXData2Low(data);
						break;

					default:
						NOT_REACHED();
				}
				break;

			case MOF_COND_VALUE_4:
				SB(order->GetXData2Ref(), 16, 1, data);
				break;

			case MOF_COND_STATION_ID:
				order->SetConditionStationID(StationID(data));
				if (ConditionVariableTestsCargoWaitingAmount(order->GetConditionVariable()) && data == order->GetConditionViaStationID()) {
					/* Clear via if station is set to the same ID */
					order->ClearConditionViaStation();
				}
				break;

			case MOF_COND_DESTINATION:
				order->SetConditionSkipToOrder(data);
				break;

			case MOF_WAYPOINT_FLAGS:
				order->SetWaypointFlags(static_cast<OrderWaypointFlags>(data));
				break;

			case MOF_SLOT:
			case MOF_SLOT_GROUP:
			case MOF_COUNTER_ID:
				order->SetDestination(data);
				break;

			case MOF_RV_TRAVEL_DIR:
				order->SetRoadVehTravelDirection((DiagDirection)data);
				break;

			case MOF_COUNTER_OP:
				order->SetCounterOperation(data);
				break;

			case MOF_COUNTER_VALUE:
				order->GetXDataRef() = data;
				break;

			case MOF_COLOUR:
				order->SetColour((Colours)data);
				break;

			case MOF_LABEL_TEXT:
				order->SetLabelText(text);
				break;

			case MOF_DEPARTURES_SUBTYPE:
				order->SetLabelSubType(static_cast<OrderLabelSubType>(data));
				break;

			default: NOT_REACHED();
		}

		/* Update the windows and full load flags, also for every vehicle that uses the same order list.
		 * R3R (KI-465 修法 D): 跟随者不在 v->FirstShared() 环里，所以用"索引持有者全集"代替环遍历，
		 * 否则被跟随表上其他段列车的 current_order 装载标志不会跟着改。 */
		OrderList *const eff_orders = host.list;
		/* R3R (第 424 轮): a loose schedule has no vehicle to carry order advice, and
		 * the holder walk below simply finds nobody, so both steps are vehicle-only. */
		if (v != nullptr) {
			Vehicle *const ring_head = eff_orders->GetFirstSharedVehicle();
			DeleteOrderWarnings(ring_head != nullptr ? ring_head : v);
		}
		std::vector<Vehicle *> r3r_holders;
		R3RForEachOrderListHolder(eff_orders, [&](Vehicle *w, bool live, bool /*parked*/, bool /*pool*/) { if (live) r3r_holders.push_back(w); });
		for (Vehicle *u : r3r_holders) {
			/* Toggle u->current_order "Full load" flag if it changed.
			 * However, as the same flag is used for depot orders, check
			 * whether we are not going to a depot as there are three
			 * cases where the full load flag can be active and only
			 * one case where the flag is used for depot orders. In the
			 * other cases for the OrderType the flags are not used,
			 * so do not care and those orders should not be active
			 * when this function is called.
			 */
			if (sel_ord == u->cur_real_order_index &&
					(u->current_order.IsType(OT_GOTO_STATION) || u->current_order.IsAnyLoadingType())) {
				if (u->current_order.GetLoadType() != order->GetLoadType()) {
					u->current_order.SetLoadType(order->GetLoadType());
				}
				if (u->current_order.GetUnloadType() != order->GetUnloadType()) {
					u->current_order.SetUnloadType(order->GetUnloadType());
				}
				switch (mof) {
					case MOF_CARGO_TYPE_UNLOAD:
						if (cargo_id == INVALID_CARGO) {
							for (CargoType i{}; i < NUM_CARGO; i++) {
								u->current_order.SetUnloadType(static_cast<OrderUnloadType>(data), i);
							}
						} else {
							u->current_order.SetUnloadType(static_cast<OrderUnloadType>(data), cargo_id);
						}
						break;

					case MOF_CARGO_TYPE_LOAD:
						if (cargo_id == INVALID_CARGO) {
							for (CargoType i{}; i < NUM_CARGO; i++) {
								u->current_order.SetLoadType(static_cast<OrderLoadType>(data), i);
							}
						} else {
							u->current_order.SetLoadType(static_cast<OrderLoadType>(data), cargo_id);
						}
						break;

					default:
						break;
				}
			}
			if (mof == MOF_RV_TRAVEL_DIR && sel_ord == u->cur_real_order_index &&
					(u->current_order.IsType(OT_GOTO_STATION) || u->current_order.IsType(OT_GOTO_WAYPOINT))) {
				u->current_order.SetRoadVehTravelDirection((DiagDirection)data);
			}
			/* R3R: keep the active (copied) station order in sync so an en-route
			 * train uses the new destination yard on its next pathfind. */
			if (mof == MOF_R3R_YARD && sel_ord == u->cur_real_order_index &&
					u->current_order.IsType(OT_GOTO_STATION)) {
				u->current_order.SetR3RYard(data);
			}
			/* R3R (第 609 轮, KI-839): keep the active (copied) couple order in
			 * sync as well. OT_GOTO_COUPLE / OT_WAIT_COUPLE never re-copy the
			 * order list into current_order while they run -- ProcessOrders()
			 * returns false for both types (order_cmd.cpp:6087-6102) -- so
			 * without this branch editing the temporary couple group of the
			 * order a train is already executing updates only the list; the
			 * whitelist, pair scan and pathfinder keep reading the stale copy
			 * (usually 0 = none) and refuse a pairing that both trains meant
			 * to allow. */
			if (sel_ord == u->cur_real_order_index &&
					(u->current_order.IsType(OT_GOTO_COUPLE) || u->current_order.IsType(OT_WAIT_COUPLE))) {
				if (mof == MOF_COUPLE_TEMP_GROUP) {
					u->current_order.SetCoupleTempGroup(order->GetCoupleTempGroup());
				} else if (mof == MOF_COUPLE_SIDE && u->current_order.IsType(OT_GOTO_COUPLE)) {
					u->current_order.SetCoupleSide(order->GetCoupleSide());
				} else if (mof == MOF_COUPLE_RECOUPLE_RUN && u->current_order.IsType(OT_GOTO_COUPLE)) {
					u->current_order.SetCoupleRecoupleRun(order->HasCoupleRecoupleRun());
				}
			}

			/* Unbunching data is no longer valid. */
			u->ResetDepotUnbunching();

			InvalidateVehicleOrder(u, VIWD_MODIFY_ORDERS);
		}

		/* R3R (第 424 轮): an ownerless schedule has no vehicle whose window
		 * InvalidateVehicleOrder() could refresh, so refresh the editor explicitly. */
		if (v == nullptr) InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}

	return CommandCost();
}

/**
 * Check if an aircraft has enough range for an order list.
 * @param v_new Aircraft to check.
 * @param v_order Vehicle currently holding the order list.
 * @return True if the aircraft has enough range for the orders, false otherwise.
 */
static bool CheckAircraftOrderDistance(const Aircraft *v_new, const Vehicle *v_order)
{
	if (v_order->GetEffectiveOrders() == nullptr || v_new->acache.cached_max_range == 0) return true;

	/* Iterate over all orders to check the distance between all
	 * 'goto' orders and their respective next order (of any type). */
	for (const Order *o : v_order->GetEffectiveOrders()->Orders()) {
		switch (o->GetType()) {
			case OT_GOTO_STATION:
			case OT_GOTO_DEPOT:
			case OT_GOTO_WAYPOINT:
				/* If we don't have a next order, we've reached the end and must check the first order instead. */
				if (GetOrderDistance(o, v_order->GetEffectiveOrders()->GetNext(o), v_order) > v_new->acache.cached_max_range_sqr) return false;
				break;

			default: break;
		}
	}

	return true;
}

static void CheckAdvanceVehicleOrdersAfterClone(Vehicle *v, DoCommandFlags flags)
{
	const Company *owner = Company::GetIfValid(v->owner);
	if (!owner || !owner->settings.advance_order_on_clone || !v->IsInDepot() || !IsDepotTile(v->tile)) return;

	std::vector<VehicleOrderID> target_orders;

	const int order_count = v->GetNumOrders();
	if (v->type == VehicleType::Aircraft) {
		for (VehicleOrderID idx = 0; idx < order_count; idx++) {
			const Order *o = v->GetOrder(idx);
			if (o->IsType(OT_GOTO_STATION) && o->GetDestination() == GetStationIndex(v->tile)) {
				target_orders.push_back(idx);
			}
		}
	} else if (GetDepotVehicleType(v->tile) == v->type) {
		for (VehicleOrderID idx = 0; idx < order_count; idx++) {
			const Order *o = v->GetOrder(idx);
			if (o->IsType(OT_GOTO_DEPOT) && o->GetDestination() == GetDepotIndex(v->tile)) {
				target_orders.push_back(idx + 1 < order_count ? idx + 1 : 0);
			}
		}
	}
	if (target_orders.empty()) return;

	VehicleOrderID skip_to = target_orders[v->unitnumber % target_orders.size()];
	Command<Commands::SkipToOrder>::Do(flags, v->index, skip_to);
}

static bool ShouldResetOrderIndicesOnOrderCopy(const Vehicle *src, const Vehicle *dst)
{
	const int num_orders = src->GetNumOrders();
	if (dst->GetNumOrders() != num_orders) return true;

	for (int i = 0; i < num_orders; i++) {
		if (!src->GetOrder(i)->Equals(*dst->GetOrder(i))) return true;
	}
	return false;
}

/**
 * Clone/share/copy an order-list of another vehicle.
 * @param flags operation to perform
 * @param action action to perform
 * @param veh_dst destination vehicle to clone orders to
 * @param veh_src source vehicle to clone orders from, if any (none for CO_UNSHARE)
 * @return the cost of this operation or an error
 */
CommandCost CmdCloneOrder(DoCommandFlags flags, CloneOptions action, VehicleID veh_dst, VehicleID veh_src)
{
	Vehicle *dst = Vehicle::GetIfValid(veh_dst);
	if (dst == nullptr || !IsCompanyBuildableVehicleType(dst) || !dst->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(dst->owner);
	if (ret.Failed()) return ret;

	switch (action) {
		case CO_SHARE: {
			Vehicle *src = Vehicle::GetIfValid(veh_src);

			/* Sanity checks */
			if (src == nullptr || !IsCompanyBuildableVehicleType(src) || !src->IsPrimaryVehicle() || dst->type != src->type || dst == src) return CMD_ERROR;

			ret = CheckOwnership(src->owner);
			if (ret.Failed()) return ret;

			/* Trucks can't share orders with busses (and visa versa) */
			if (src->type == VehicleType::Road && RoadVehicle::From(src)->IsBus() != RoadVehicle::From(dst)->IsBus()) {
				return CMD_ERROR;
			}

			/* Is the vehicle already in the shared list? */
			if (src->FirstShared() == dst->FirstShared()) return CMD_ERROR;

			for (const Order *order : src->Orders()) {
				if (OrderGoesToStation(dst, order)) {
					/* Allow copying unreachable destinations if they were already unreachable for the source.
					 * This is basically to allow cloning / autorenewing / autoreplacing vehicles, while the stations
					 * are temporarily invalid due to reconstruction. */
					const Station *st = Station::Get(order->GetDestination().ToStationID());
					if (CanVehicleUseStation(src, st) && !CanVehicleUseStation(dst, st)) {
						return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_COPY_SHARE_ORDER, GetVehicleCannotUseStationReason(dst, st));
					}
				}
				if (OrderGoesToRoadDepot(dst, order)) {
					const Depot *dp = Depot::GetIfValid(order->GetDestination().ToDepotID());
					if (dp != nullptr && (GetPresentRoadTypes(dp->xy) & RoadVehicle::From(dst)->compatible_roadtypes).None()) {
						return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_COPY_SHARE_ORDER, RoadTypeIsTram(RoadVehicle::From(dst)->roadtype) ? STR_ERROR_NO_STOP_COMPATIBLE_TRAM_TYPE : STR_ERROR_NO_STOP_COMPATIBLE_ROAD_TYPE);
					}
				}
			}

			/* Check for aircraft range limits. */
			if (dst->type == VehicleType::Aircraft && !CheckAircraftOrderDistance(Aircraft::From(dst), src)) {
				return CommandCost(STR_ERROR_AIRCRAFT_NOT_ENOUGH_RANGE);
			}

			/* R3R (KI-465 修法 D): a follower's `orders` points at its own list while the
			 * schedule it actually runs lives behind r3r_follow_orders. Sharing "the orders
			 * of src" would silently share that idle own list instead. Turning a borrow
			 * into a native shared chain would break the ownership invariant (every live
			 * OrderList must have a vehicle which points at it through `orders`), so
			 * refuse instead of corrupting the pointer graph. */
			if (src->IsR3RFollower() || dst->IsR3RFollower()) return CMD_ERROR;

			if (src->orders == nullptr && !OrderList::CanAllocateItem()) {
				return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);
			}

			if (flags.Test(DoCommandFlag::Execute)) {
				/* If the destination vehicle had a OrderList, destroy it.
				 * We reset the order indices, if the new orders are different.
				 * (We mainly do this to keep the order indices valid and in range.) */
				DeleteVehicleOrders(dst, false, ShouldResetOrderIndicesOnOrderCopy(src, dst));
				dst->dispatch_records.clear();

				dst->orders = src->orders;

				/* Link this vehicle in the shared-list */
				dst->AddToShared(src);


				/* Set automation bit if target has it. */
				if (src->vehicle_flags.Test(VehicleFlag::AutomateTimetable)) {
					dst->vehicle_flags.Set(VehicleFlag::AutomateTimetable);
				} else {
					dst->vehicle_flags.Reset(VehicleFlag::AutomateTimetable);
				}
				/* Set auto separation bit if target has it. */
				if (src->vehicle_flags.Test(VehicleFlag::TimetableSeparation)) {
					dst->vehicle_flags.Set(VehicleFlag::TimetableSeparation);
				} else {
					dst->vehicle_flags.Reset(VehicleFlag::TimetableSeparation);
				}
				/* Set manual dispatch bit if target has it. */
				if (src->vehicle_flags.Test(VehicleFlag::ScheduledDispatch)) {
					dst->vehicle_flags.Set(VehicleFlag::ScheduledDispatch);
				} else {
					dst->vehicle_flags.Reset(VehicleFlag::ScheduledDispatch);
				}
				dst->vehicle_flags.Reset(VehicleFlag::AutofillTimetable);
				dst->vehicle_flags.Reset(VehicleFlag::AutofillPreserveWaitTime);

				dst->StopSeparation();

				InvalidateVehicleOrder(dst, VIWD_REMOVE_ALL_ORDERS);
				InvalidateVehicleOrder(src, VIWD_MODIFY_ORDERS);

				InvalidateWindowClassesData(GetWindowClassForVehicleType(dst->type));
				InvalidateWindowClassesData(WindowClass::DepartureBoard);

				CheckAdvanceVehicleOrdersAfterClone(dst, flags);
			}
			break;
		}

		case CO_COPY: {
			Vehicle *src = Vehicle::GetIfValid(veh_src);

			/* Sanity checks */
			if (src == nullptr || !IsCompanyBuildableVehicleType(src) || !src->IsPrimaryVehicle() || dst->type != src->type || dst == src) return CMD_ERROR;

			if (!IsInfrastructureSharingEnabled(src->type)) {
				CommandCost ret = CheckOwnership(src->owner);
				if (ret.Failed()) return ret;
			}

			/* Trucks can't copy all the orders from busses (and visa versa),
			 * and neither can helicopters and aircraft. */
			for (const Order *order : src->Orders()) {
				if (OrderGoesToStation(dst, order)) {
					const Station *st = Station::Get(order->GetDestination().ToStationID());
					if (!CanVehicleUseStation(dst, st)) {
						return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_COPY_SHARE_ORDER, GetVehicleCannotUseStationReason(dst, st));
					}
				}
				if (OrderGoesToRoadDepot(dst, order)) {
					const Depot *dp = Depot::GetIfValid(order->GetDestination().ToDepotID());
					if (dp != nullptr && (GetPresentRoadTypes(dp->xy) & RoadVehicle::From(dst)->compatible_roadtypes).None()) {
						return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_COPY_SHARE_ORDER, RoadTypeIsTram(RoadVehicle::From(dst)->roadtype) ? STR_ERROR_NO_STOP_COMPATIBLE_TRAM_TYPE : STR_ERROR_NO_STOP_COMPATIBLE_ROAD_TYPE);
					}
				}
			}

			/* Check for aircraft range limits. */
			if (dst->type == VehicleType::Aircraft && !CheckAircraftOrderDistance(Aircraft::From(dst), src)) {
				return CommandCost(STR_ERROR_AIRCRAFT_NOT_ENOUGH_RANGE);
			}

			/* make sure there are orders available */
			if (!OrderList::CanAllocateItem()) {
				return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);
			}

			if (flags.Test(DoCommandFlag::Execute)) {
				/* If the destination vehicle had an order list, destroy the chain but keep the OrderList.
				 * We only the order indices, if the new orders are different.
				 * (We mainly do this to keep the order indices valid and in range.) */
				DeleteVehicleOrders(dst, true, ShouldResetOrderIndicesOnOrderCopy(src, dst));
				dst->dispatch_records.clear();

				std::vector<Order> dst_orders;
				for (const Order *order : src->Orders()) {
					dst_orders.emplace_back(*order); // clone order
					TraceRestrictRemoveNonOwnedReferencesFromOrder(&dst_orders.back(), dst->owner);
				}
				if (dst->orders != nullptr) {
					assert(dst->orders->GetNumOrders() == 0);
					assert(!dst->orders->IsShared());
					delete dst->orders;
					dst->orders = nullptr;
				}
				assert(OrderList::CanAllocateItem());
				dst->orders = OrderList::Create(std::move(dst_orders), dst);

				/* Copy over scheduled dispatch data */
				assert(dst->orders != nullptr);
				if (src->GetEffectiveOrders() != nullptr) {
					dst->orders->GetScheduledDispatchScheduleSet() = src->GetEffectiveOrders()->GetScheduledDispatchScheduleSet();
					for (DispatchSchedule &ds : dst->orders->GetScheduledDispatchScheduleSet()) {
						ds.ResetStateAfterClone();
					}
				}

				/* Set automation bit if target has it. */
				if (src->vehicle_flags.Test(VehicleFlag::AutomateTimetable)) {
					dst->vehicle_flags.Set(VehicleFlag::AutomateTimetable);
					dst->vehicle_flags.Reset(VehicleFlag::AutofillTimetable);
					dst->vehicle_flags.Reset(VehicleFlag::AutofillPreserveWaitTime);
				} else {
					dst->vehicle_flags.Reset(VehicleFlag::AutomateTimetable);
				}
				/* Set auto separation bit if target has it. */
				if (src->vehicle_flags.Test(VehicleFlag::TimetableSeparation)) {
					dst->vehicle_flags.Set(VehicleFlag::TimetableSeparation);
				} else {
					dst->vehicle_flags.Reset(VehicleFlag::TimetableSeparation);
				}
				/* Set manual dispatch bit if target has it. */
				if (src->vehicle_flags.Test(VehicleFlag::ScheduledDispatch)) {
					dst->vehicle_flags.Set(VehicleFlag::ScheduledDispatch);
				} else {
					dst->vehicle_flags.Reset(VehicleFlag::ScheduledDispatch);
				}

				InvalidateVehicleOrder(dst, VIWD_REMOVE_ALL_ORDERS);

				InvalidateWindowClassesData(GetWindowClassForVehicleType(dst->type));
				InvalidateWindowClassesData(WindowClass::DepartureBoard);

				CheckAdvanceVehicleOrdersAfterClone(dst, flags);
			}
			break;
		}

		case CO_UNSHARE: return DecloneOrder(dst, flags);
		default: return CMD_ERROR;
	}

	return CommandCost();
}

/**
 * Clone/share/copy an order-list of another vehicle.
 * @param flags operation to perform
 * @param veh_dst destination vehicle to copy orders to
 * @param veh_src source vehicle to copy orders from
 * @param insert_pos position to insert orders
 * @return the cost of this operation or an error
 */
CommandCost CmdInsertOrdersFromVehicle(DoCommandFlags flags, VehicleID veh_dst, VehicleID veh_src, VehicleOrderID insert_pos)
{
	Vehicle *dst = Vehicle::GetIfValid(veh_dst);
	if (dst == nullptr || !IsCompanyBuildableVehicleType(dst) || !dst->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = CheckOwnership(dst->owner);
	if (ret.Failed()) return ret;

	const Vehicle *src = Vehicle::GetIfValid(veh_src);

	/* Sanity checks */
	if (src == nullptr || !IsCompanyBuildableVehicleType(src) || !src->IsPrimaryVehicle() || dst->type != src->type || dst == src || src->FirstShared() == dst->FirstShared()) return CMD_ERROR;

	if (insert_pos > dst->GetNumOrders()) return CMD_ERROR;

	if (!IsInfrastructureSharingEnabled(src->type)) {
		CommandCost ret = CheckOwnership(src->owner);
		if (ret.Failed()) return ret;
	}

	if (src->GetEffectiveOrders() == nullptr) return CommandCost();

	/* R3R (KI-465 修法 D): 写入的目标恒为「这列车实际在跑的表」。跟随者的
	 * `orders` 可能是空表（甚至为空指针），照旧写 dst->orders 会造出一张
	 * 玩家看不见、列车也不执行的影子表。 */
	OrderList *const eff_dst = dst->GetEffectiveOrders();

	/* make sure there are orders available */
	if (eff_dst == nullptr && !OrderList::CanAllocateItem()) {
		return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);
	}

	if (src->GetNumOrders() + dst->GetNumOrders() > MAX_VEH_ORDER_ID) return CommandCost(STR_ERROR_TOO_MANY_ORDERS);

	if (dst->HasUnbunchingOrder()) {
		if (src->HasFullLoadOrder()) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_COPY_SHARE_ORDER, STR_ERROR_UNBUNCHING_NO_UNBUNCHING_FULL_LOAD);
		if (src->HasUnbunchingOrder()) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_COPY_SHARE_ORDER, STR_ERROR_UNBUNCHING_ONLY_ONE_ALLOWED);
		if (src->HasConditionalOrder()) return CommandCost::DualErrorMessage(STR_ERROR_CAN_T_COPY_SHARE_ORDER, STR_ERROR_UNBUNCHING_NO_UNBUNCHING_CONDITIONAL);
	}

	const VehicleOrderID new_orders_start = dst->GetNumOrders();
	const uint existing_schedule_count = (eff_dst != nullptr) ? eff_dst->GetScheduledDispatchScheduleCount() : 0;

	/* Copy over scheduled dispatch data */
	if (flags.Test(DoCommandFlag::Execute)) {
		if (dst->GetEffectiveOrders() == nullptr) {
			dst->orders = OrderList::Create(nullptr, dst);
		}

		const std::vector<DispatchSchedule> &src_scheds = src->GetEffectiveOrders()->GetScheduledDispatchScheduleSet();
		std::vector<DispatchSchedule> &dst_scheds = dst->GetEffectiveOrders()->GetScheduledDispatchScheduleSet();
		dst_scheds.reserve(dst_scheds.size() + src_scheds.size());
		for (const DispatchSchedule &src_ds : src_scheds) {
			dst_scheds.push_back(src_ds);
			dst_scheds.back().ResetStateAfterClone();
		}
	}

	for (const Order *src_order : src->Orders()) {
		/* Clone order and link in list */
		Order order(*src_order);
		TraceRestrictRemoveNonOwnedReferencesFromOrder(&order, dst->owner);
		if (order.IsType(OT_CONDITIONAL)) {
			order.SetConditionSkipToOrder(order.GetConditionSkipToOrder() + new_orders_start);
			if (order.GetConditionVariable() == OrderConditionVariable::DispatchSlot && order.GetConditionDispatchScheduleID() != UINT16_MAX) {
				order.SetConditionDispatchScheduleID(static_cast<uint16_t>(order.GetConditionDispatchScheduleID() + existing_schedule_count));
			}
		}
		if (order.GetDispatchScheduleIndex() >= 0) {
			order.SetDispatchScheduleIndex(order.GetDispatchScheduleIndex() + existing_schedule_count);
		}

		CommandCost ret = PreInsertOrderCheck(dst, order, {CmdInsertOrderIntlFlag::AllowLoadByCargoType, CmdInsertOrderIntlFlag::NoUnbunchChecks, CmdInsertOrderIntlFlag::NoConditionTargetCheck});
		if (ret.Failed()) {
			if (flags.Test(DoCommandFlag::Execute)) {
				/* Remove partially inserted orders */
				while (dst->GetNumOrders() > new_orders_start) {
					dst->GetEffectiveOrders()->DeleteOrderAt(dst->GetNumOrders() - 1);
				}
			}
			return ret;
		}

		if (flags.Test(DoCommandFlag::Execute)) dst->GetEffectiveOrders()->InsertOrderAt(std::move(order), dst->GetNumOrders());
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		CmdMoveOrder(flags, veh_dst, new_orders_start, insert_pos, dst->GetNumOrders() - new_orders_start);

		/* R3R (KI-465 修法 D): 刷新每一辆使用这张表的列车，跟随者不在环里。 */
		R3RForEachOrderListHolder(dst->GetEffectiveOrders(), [&](Vehicle *u, bool live, bool /*parked*/, bool /*pool*/) {
			if (!live) return;
			u->ResetDepotUnbunching();

			InvalidateVehicleOrder(u, VIWD_MODIFY_ORDERS);
		});
		InvalidateWindowClassesData(GetWindowClassForVehicleType(dst->type));
		InvalidateWindowClassesData(WindowClass::DepartureBoard);
	}

	return CommandCost();
}

/**
 * Add/remove refit orders from an order
 * @param flags operation to perform
 * @param veh VehicleIndex of the vehicle having the order
 * @param order_number number of order to modify
 * @param cargo CargoType
 * @return the cost of this operation or an error
 */
CommandCost CmdOrderRefit(DoCommandFlags flags, VehicleID veh, VehicleOrderID order_number, CargoType cargo)
{
	if (cargo >= NUM_CARGO && cargo != CARGO_NO_REFIT && cargo != CARGO_AUTO_REFIT) return CMD_ERROR;

	Vehicle *v = Vehicle::GetIfValid(veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	Order *order = v->GetOrder(order_number);
	if (order == nullptr) return CMD_ERROR;

	if (!order->IsType(OT_GOTO_DEPOT) && !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;

	/* Automatic refit cargo is only supported for goto station orders. */
	if (cargo == CARGO_AUTO_REFIT && !order->IsType(OT_GOTO_STATION)) return CMD_ERROR;

	if (order->GetLoadType() == OrderLoadType::NoLoad) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		order->SetRefit(cargo);

		/* Make the depot order an 'always go' order. */
		if (cargo != CARGO_NO_REFIT && order->IsType(OT_GOTO_DEPOT)) {
			order->SetDepotOrderType(OrderDepotTypeFlags{order->GetDepotOrderType()}.Reset(OrderDepotTypeFlag::Service));
			order->SetDepotActionType((OrderDepotActionFlags)(order->GetDepotActionType() & ~(ODATFB_HALT | ODATFB_SELL)));
		}

		/* R3R (KI-465 修法 D): refit 也是"表里某一条"的属性，跟随者同样要吃。 */
		R3RForEachOrderListHolder(v->GetEffectiveOrders(), [&](Vehicle *u, bool live, bool /*parked*/, bool /*pool*/) {
			if (!live) return;
			/* Update any possible open window of the vehicle */
			InvalidateVehicleOrder(u, VIWD_MODIFY_ORDERS);

			/* If the vehicle has already got the order to modify as the current order, then update the current order as well */
			if (u->cur_real_order_index == order_number && (!order->IsType(OT_GOTO_DEPOT) || u->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders))) {
				u->current_order.SetRefit(cargo);
			}
		});
	}

	return CommandCost();
}


/**
 * Check the orders of a vehicle, to see if there are invalid orders and stuff
 * @param v The vehicle to check.
 */
void CheckOrders(const Vehicle *v)
{
	/* Does the user want us to check things? */
	if (_settings_client.gui.order_review_system == OrderReviewSystem::Off) return;

	/* Ignore crashed vehicles. */
	if (v->vehstatus.Test(VehState::Crashed)) return;

	/* Maybe ignore stopped vehicles. */
	if (_settings_client.gui.order_review_system == OrderReviewSystem::ExcludeStopped && v->vehstatus.Test(VehState::Stopped)) return;

	/* Do nothing if we're not the first vehicle in a share-chain. */
	if (v->FirstShared() != v) return;

	/* Only check every 20 days, so that we don't flood the message log */
	/* The check is skipped entirely in case the current vehicle is virtual (a.k.a a 'template train') */
	if (v->owner == _local_company && v->day_counter % 20 == 0 && !HasBit(v->subtype, GVSF_VIRTUAL)) {
		StringID message = INVALID_STRING_ID;

		/* Check the order list */
		int n_st = 0;
		bool has_depot_order = false;

		for (const Order *order : v->Orders()) {
			/* Dummy order? */
			if (order->IsType(OT_DUMMY)) {
				message = STR_NEWS_VEHICLE_HAS_VOID_ORDER;
				break;
			}
			/* Does station have a load-bay for this vehicle? */
			if (order->IsType(OT_GOTO_STATION)) {
				const Station *st = Station::Get(order->GetDestination().ToStationID());

				n_st++;
				if (!CanVehicleUseStation(v, st)) {
					message = STR_NEWS_VEHICLE_HAS_INVALID_ENTRY;
				} else if (v->type == VehicleType::Aircraft &&
							(AircraftVehInfo(v->engine_type)->subtype & AIR_FAST) &&
							st->airport.GetFTA()->flags.Test(AirportFTAClass::Flag::ShortStrip) &&
							!_cheats.no_jetcrash.value &&
							message == INVALID_STRING_ID) {
					message = STR_NEWS_PLANE_USES_TOO_SHORT_RUNWAY;
				}
			}
			if (order->IsType(OT_GOTO_DEPOT)) {
				has_depot_order = true;
			}
		}

		/* Check if the last and the first order are the same, and the first order is a go to order */
		if (v->GetNumOrders() > 1 && v->GetEffectiveOrders()->GetFirstOrder()->IsGotoOrder()) {
			const Order *last = v->GetLastOrder();

			if (v->GetEffectiveOrders()->GetFirstOrder()->Equals(*last)) {
				message = STR_NEWS_VEHICLE_HAS_DUPLICATE_ENTRY;
			}
		}

		/* Do we only have 1 station in our order list? */
		if (n_st < 2 && message == INVALID_STRING_ID) message = STR_NEWS_VEHICLE_HAS_TOO_FEW_ORDERS;

#ifdef WITH_ASSERT
		if (v->GetEffectiveOrders() != nullptr) v->GetEffectiveOrders()->DebugCheckSanity();
#endif

		if (message == INVALID_STRING_ID && !has_depot_order && v->type != VehicleType::Aircraft) {
			if (_settings_client.gui.no_depot_order_warn == 1 ||
					(_settings_client.gui.no_depot_order_warn == 2 && _settings_game.difficulty.vehicle_breakdowns != VehicleBreakdowns::None)) {
				message = STR_NEWS_VEHICLE_NO_DEPOT_ORDER;
			}
		}

		/* We don't have a problem */
		if (message == INVALID_STRING_ID) return;

		AddVehicleAdviceNewsItem(AdviceType::Order, GetEncodedString(message, v->index), v->index);
	}
}

static bool _remove_order_from_all_vehicles_batch = false;
std::vector<uint32_t> _remove_order_from_all_vehicles_depots;

static bool IsBatchRemoveOrderDepotRemoved(DestinationID destination)
{
	if (static_cast<size_t>(destination.base() / 32) >= _remove_order_from_all_vehicles_depots.size()) return false;

	return HasBit(_remove_order_from_all_vehicles_depots[destination.base() / 32], destination.base() % 32);
}

void StartRemoveOrderFromAllVehiclesBatch()
{
	assert(_remove_order_from_all_vehicles_batch == false);
	_remove_order_from_all_vehicles_batch = true;
}

void StopRemoveOrderFromAllVehiclesBatch()
{
	assert(_remove_order_from_all_vehicles_batch == true);
	_remove_order_from_all_vehicles_batch = false;

	/* Go through all vehicles */
	for (Vehicle *v : Vehicle::IterateFrontOnly()) {
		if (v->type == VehicleType::Aircraft) continue;

		Order *order = &v->current_order;
		if (order->IsType(OT_GOTO_DEPOT) && IsBatchRemoveOrderDepotRemoved(order->GetDestination())) {
			order->MakeDummy();
			SetWindowDirty(WindowClass::VehicleView, v->index);
		}

		/* order list */
		if (v->FirstShared() != v) continue;

		RemoveVehicleOrdersIf(v, [&](const Order *o) {
			OrderType ot = o->GetType();
			if (ot != OT_GOTO_DEPOT) return false;
			if ((o->GetDepotActionType() & ODATFB_NEAREST_DEPOT) != 0) return false;
			return IsBatchRemoveOrderDepotRemoved(o->GetDestination());
		});
	}

	_remove_order_from_all_vehicles_depots.clear();
}

/**
 * Removes an order from all vehicles. Triggers when, say, a station is removed.
 * @param type The type of the order (OT_GOTO_[STATION|DEPOT|WAYPOINT]).
 * @param destination The destination. Can be a StationID, DepotID or WaypointID.
 * @param hangar Only used for airports in the destination.
 *               When false, remove airport and hangar orders.
 *               When true, remove either airport or hangar order.
 */
void RemoveOrderFromAllVehicles(OrderType type, DestinationID destination, bool hangar)
{
	if (destination == ((type == OT_GOTO_DEPOT) ? (DestinationID)DepotID::Invalid() : (DestinationID)StationID::Invalid())) return;

	OrderBackup::RemoveOrder(type, destination, hangar);

	if (_remove_order_from_all_vehicles_batch && type == OT_GOTO_DEPOT && !hangar) {
		std::vector<uint32_t> &ids = _remove_order_from_all_vehicles_depots;
		uint32_t word_idx = destination.base() / 32;
		if (word_idx >= ids.size()) ids.resize(word_idx + 1);
		SetBit(ids[word_idx], destination.base() % 32);
		return;
	}

	/* Aircraft have StationIDs for depot orders and never use DepotIDs
	 * This fact is handled specially below
	 */

	/* Go through all vehicles */
	for (Vehicle *v : Vehicle::IterateFrontOnly()) {
		Order *order = &v->current_order;
		if ((v->type == VehicleType::Aircraft && order->IsType(OT_GOTO_DEPOT) && !hangar ? OT_GOTO_STATION : order->GetType()) == type &&
				(!hangar || v->type == VehicleType::Aircraft) && order->GetDestination() == destination) {
			order->MakeDummy();
			InvalidateWindowData(WindowClass::VehicleView, v->index);
		}

		/* order list */
		if (v->FirstShared() != v) continue;

		RemoveVehicleOrdersIf(v, [&](const Order *o) {
			OrderType ot = o->GetType();
			if (ot == OT_CONDITIONAL) {
				if (type == OT_GOTO_STATION && ConditionVariableTestsCargoWaitingAmount(o->GetConditionVariable())) {
					if (order->GetConditionViaStationID() == destination) order->SetConditionViaStationID(StationID::Invalid());
				}
				if (type == OT_GOTO_STATION && ConditionVariableHasStationID(o->GetConditionVariable())) {
					if (order->GetConditionStationID() == destination) order->SetConditionStationID(StationID::Invalid());
				}
				return false;
			}
			if (ot == OT_GOTO_DEPOT && (o->GetDepotActionType() & ODATFB_NEAREST_DEPOT) != 0) return false;
			if (ot == OT_GOTO_DEPOT && hangar && v->type != VehicleType::Aircraft) return false; // Not an aircraft? Can't have a hangar order.
			if (ot == OT_IMPLICIT || (v->type == VehicleType::Aircraft && ot == OT_GOTO_DEPOT && !hangar)) ot = OT_GOTO_STATION;
			if (ot == OT_LABEL && IsDestinationOrderLabelSubType(o->GetLabelSubType()) && (type == OT_GOTO_STATION || type == OT_GOTO_WAYPOINT) && o->GetDestination() == destination) return true;
			return (ot == type && o->GetDestination() == destination);
		});
	}
}

/**
 * R3R (第 418 轮 排程池): the company which owns this schedule.
 *
 * An ownerless ("loose") schedule has no vehicle which could be asked, so the owning
 * company is stored in the order list itself. A schedule which is in use falls back to
 * the owner of its shared chain, which is the authoritative answer anyway.
 */
CompanyID OrderList::GetR3RScheduleOwner() const
{
	if (this->r3r_owner != CompanyID::Invalid()) return this->r3r_owner;
	const Vehicle *const first = this->first_shared;
	return (first != nullptr) ? first->owner : CompanyID::Invalid();
}

/**
 * R3R (第 418 轮 排程池): may \a company point its vehicles at \a list?
 *
 * - the owning company always may;
 * - a public schedule may be used by every company (only the owner may rename it or
 *   make it private again);
 * - a schedule carried in from an older savegame records no owner at all, so it is
 *   never locked away from the player.
 */
bool R3RScheduleAccessibleBy(const OrderList *list, CompanyID company)
{
	if (list == nullptr) return false;
	const CompanyID owner = list->GetR3RScheduleOwner();
	if (owner == CompanyID::Invalid()) return true;
	return owner == company || list->IsR3RSchedulePublic();
}

/**
 * R3R (第 418 轮 排程池): may \a company edit the metadata (name, public flag) of
 * \a list? Publishing is a unilateral act of the owner, so it is never granted by the
 * public flag itself.
 */
static bool R3RScheduleEditableBy(const OrderList *list, CompanyID company)
{
	if (list == nullptr) return false;
	const CompanyID owner = list->GetR3RScheduleOwner();
	return owner == CompanyID::Invalid() || owner == company;
}

/**
 * R3R (第 417 轮 排程池): create an ownerless ("loose") schedule in the schedule pool.
 *
 * A loose schedule is a normal OrderList which no vehicle points at, so it has
 * `first_shared == nullptr` and `num_vehicles == 0`. It lives in `_orderlist_pool`
 * just like a shared one, which means Save_ORDL() writes it out for free and the
 * savegame format does not change.
 *
 * @param copy_from 0 to create an empty schedule, otherwise (OrderList index + 1) of a
 *                  schedule whose orders are copied into the new one. An empty loose
 *                  schedule cannot be edited (the order window always needs a vehicle),
 *                  so the GUI creates loose schedules by copying an existing one.
 */
CommandCost CmdR3RCreateLooseSchedule(DoCommandFlags flags, uint32_t copy_from)
{
	if (copy_from != 0 && !OrderList::IsValidID(OrderListID(copy_from - 1))) return CMD_ERROR;

	/* Same Pool::GetNew() gate the command layer always respects (see the KI-186 note
	 * in DecoupleTrain): the debug build asserts that CanAllocateItem() was asked. */
	if (!OrderList::CanAllocateItem()) return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);

	if (flags.Test(DoCommandFlag::Execute)) {
		OrderList *const list = OrderList::Create(nullptr, static_cast<Vehicle *>(nullptr));
		/* R3R (第 418 轮): a loose schedule has no vehicle which could tell who owns it,
		 * so the creating company becomes its owner. This is also the company which may
		 * rename / delete / publish it. */
		list->SetR3RScheduleStoredOwner(_current_company);
		if (copy_from != 0) {
			const OrderList *const src = OrderList::GetIfValid(OrderListID(copy_from - 1));
			if (src != nullptr) {
				list->CopyOrderListContents(*src);
				/* The copied contents carry the source's ownership (first_shared and the
				 * shared-chain counters). A loose schedule owns nothing and has never been
				 * registered in any destination reference list, so recompute from scratch. */
				list->Initialize(nullptr);
			}
		}
		/* R3R (第 419 轮): the schedule pool window has to show the new row right away
		 * instead of only after it is reopened (KI-596). */
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * R3R (第 417 轮 排程池): delete an ownerless schedule from the schedule pool.
 *
 * Only a list which no vehicle points at may be deleted; deleting an in-use list
 * would leave that vehicle with a dangling `orders` pointer. Hard (anti-crash)
 * validation only -- the player is free to delete any loose schedule.
 */
CommandCost CmdR3RDeleteLooseSchedule(DoCommandFlags flags, uint32_t ol_index)
{
	if (!OrderList::IsValidID(OrderListID(ol_index))) return CMD_ERROR;
	OrderList *const list = OrderList::GetIfValid(OrderListID(ol_index));
	if (list == nullptr) return CMD_ERROR;

	/* Anti-crash guard: the list must have no owner at all. */
	if (list->GetFirstSharedVehicle() != nullptr || list->GetNumVehicles() != 0) return CMD_ERROR;

	/* R3R (round 641, KI-877): 无主排程仍可能正被 R3R 借用/悬挂引用（调度池领用的
	 * 分配表、耦合期间挂起在 r3r_pool_orders 的池表）。删掉它会把引用方留在已释放
	 * 的表上（或让 FreeChain 误把借用关系改成归属），因此禁止删除任何仍被引用的表。 */
	for (const Vehicle *w : Vehicle::Iterate()) {
		if (w->orders == list || w->orders_backup == list ||
				w->r3r_follow_orders == list || w->r3r_pool_orders == list ||
				w->r3r_assigned_orders == list) {
			return CMD_ERROR;
		}
	}

	/* R3R (第 418 轮): only the owning company may delete a schedule. */
	if (!R3RScheduleEditableBy(list, _current_company)) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		list->FreeChain(false);
		/* R3R (第 419 轮): drop the deleted row from the schedule pool window at once
		 * (KI-596, same defect as creation). */
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * R3R (第 421 轮, C-8 / E-2): fetch an ownerless schedule which \a _current_company may edit.
 *
 * Only lists which no vehicle points at are accepted: a list that some vehicle runs is
 * edited through that vehicle (the VehicleOrders window and the normal order commands),
 * which is what keeps the per-vehicle order indices (`cur_real_order_index` and friends)
 * consistent. An ownerless list has no such indices at all, so editing it is a plain
 * OrderList mutation.
 *
 * @return the list, or nullptr when it does not exist, is in use, or belongs to another company.
 */
static OrderList *R3RGetEditableLooseSchedule(uint32_t ol_index)
{
	if (!OrderList::IsValidID(OrderListID(ol_index))) return nullptr;
	OrderList *const list = OrderList::GetIfValid(OrderListID(ol_index));
	if (list == nullptr) return nullptr;
	/* R3R (第 654 轮): 玩家口径——所有排程编辑入口一律走无主排程编辑器，所以本编辑器
	 * 也必须能编辑「有主」的排程（自有/分配得/借用得都可能指向有主表）。权限仍按
	 * R3RScheduleEditableBy 判：仅属主公司可编辑；别家公司的公开排程只读（命令拒绝）。
	 * 坐标持有者（活表/书签/池槽）的同步由下方的 R3RAdjustLooseHolders* 负责，与
	 * 原生订单编辑命令同口径。 */
	if (!R3RScheduleEditableBy(list, _current_company)) return nullptr;
	return list;
}

/**
 * R3R (round 641, KI-877): 无主排程（排程池 / 调度池领用的分配表）也可能被列车
 * 正在借用/悬挂引用。所有编辑命令都必须像车辆命令一样同步维护三类坐标：
 * 活表索引（GetEffectiveOrders() == list 的跟随者）、自有表书签（orders == list
 * 或旧的 orders_backup == list）、悬挂池层进度（r3r_pool_orders == list）。
 */
static void R3RAdjustLooseHoldersForInsert(OrderList *list, VehicleOrderID at)
{
	const VehicleOrderID num = list->GetNumOrders();
	R3RForEachOrderListHolder(list, [&](Vehicle *u, bool live, bool parked, bool pool) {
		if (live) {
			if (at <= u->cur_real_order_index) {
				if ((uint)u->cur_real_order_index + 1 < (uint)num) u->cur_real_order_index++;
			}
			if (at == u->cur_implicit_order_index && u->IsGroundVehicle()) {
				u->GetGroundVehicleFlags().Set(GroundVehicleFlag::SuppressImplicitOrders);
			}
			if (at <= u->cur_implicit_order_index) {
				if ((uint)u->cur_implicit_order_index + 1 < (uint)num) u->cur_implicit_order_index++;
			}
			if (u->cur_timetable_order_index != INVALID_VEH_ORDER_ID && at <= u->cur_timetable_order_index) {
				if ((uint)u->cur_timetable_order_index + 1 < (uint)num) u->cur_timetable_order_index++;
			}
			u->ResetDepotUnbunching();
			InvalidateVehicleOrder(u, INVALID_VEH_ORDER_ID | (at << 16));
		}
		if (parked) R3RAdjustBookmarkForInsert(u, at, num);
		if (pool) R3RAdjustPoolSlotsForInsert(u, at, num);
	});
}

static void R3RAdjustLooseHoldersForDelete(OrderList *list, VehicleOrderID sel)
{
	const VehicleOrderID num = list->GetNumOrders();
	R3RForEachOrderListHolder(list, [&](Vehicle *u, bool live, bool parked, bool pool) {
		if (live) {
			if (sel == u->cur_real_order_index && u->current_order.IsAnyLoadingType()) {
				CancelLoadingDueToDeletedOrder(u);
			}
			if (sel < u->cur_real_order_index) {
				u->cur_real_order_index--;
			} else if (sel == u->cur_real_order_index) {
				u->UpdateRealOrderIndex();
			}
			if (sel < u->cur_implicit_order_index) {
				u->cur_implicit_order_index--;
			} else if (sel == u->cur_implicit_order_index) {
				if (u->cur_implicit_order_index >= num) u->cur_implicit_order_index = 0;
				while (num > 0 && u->cur_implicit_order_index != u->cur_real_order_index &&
						!u->GetOrder(u->cur_implicit_order_index)->IsType(OT_IMPLICIT)) {
					u->cur_implicit_order_index++;
					if (u->cur_implicit_order_index >= num) u->cur_implicit_order_index = 0;
				}
			}
			u->ResetDepotUnbunching();
			if (u->cur_timetable_order_index != INVALID_VEH_ORDER_ID) {
				if (sel < u->cur_timetable_order_index) {
					u->cur_timetable_order_index--;
				} else if (sel == u->cur_timetable_order_index) {
					u->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
				}
			}
			InvalidateVehicleOrder(u, sel | (INVALID_VEH_ORDER_ID << 16));
		}
		if (parked) R3RAdjustBookmarkForDelete(u, sel, num);
		if (pool) R3RAdjustPoolSlotsForDelete(u, sel, num);
	});
}

static void R3RAdjustLooseHoldersForMove(OrderList *list, VehicleOrderID moving_order, VehicleOrderID target_order, uint16_t count, VehicleOrderID order_count)
{
	auto adjust_order_idx = [&](VehicleOrderID idx) -> VehicleOrderID {
		if (idx == INVALID_VEH_ORDER_ID || idx >= order_count) return idx;
		if (idx >= moving_order && idx < moving_order + count) return (VehicleOrderID)(target_order + (idx - moving_order));
		if (idx > moving_order && idx <= target_order) return (VehicleOrderID)(idx - count);
		if (idx < moving_order && idx >= target_order) return (VehicleOrderID)(idx + count);
		return idx;
	};
	R3RForEachOrderListHolder(list, [&](Vehicle *u, bool live, bool parked, bool pool) {
		if (live) {
			u->cur_real_order_index = adjust_order_idx(u->cur_real_order_index);
			u->cur_implicit_order_index = adjust_order_idx(u->cur_implicit_order_index);
			u->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
			u->ResetDepotUnbunching();
			InvalidateVehicleOrderOnMove(u, moving_order, target_order, count);
		}
		if (parked) {
			u->orders_backup_real_index = adjust_order_idx(u->orders_backup_real_index);
			u->orders_backup_implicit_index = adjust_order_idx(u->orders_backup_implicit_index);
			u->orders_backup_timetable_index = adjust_order_idx(u->orders_backup_timetable_index);
		}
		if (pool) {
			u->r3r_pool_real_index = adjust_order_idx(u->r3r_pool_real_index);
			u->r3r_pool_implicit_index = adjust_order_idx(u->r3r_pool_implicit_index);
			u->r3r_pool_timetable_index = adjust_order_idx(u->r3r_pool_timetable_index);
		}
	});
}

/** R3R: InsertOrder 里的 conditional skip-to 右移规则，供无主排程编辑复用。 */
static void R3RAdjustConditionalSkipsForInsert(OrderList *list, VehicleOrderID at)
{
	const VehicleOrderID num = list->GetNumOrders();
	if (num == 0) return;
	VehicleOrderID cur_order_id = 0;
	if (at + 1 == num && at > 0) cur_order_id = at - 1;
	for (Order *order : list->Orders()) {
		if (order->IsType(OT_CONDITIONAL)) {
			VehicleOrderID order_id = order->GetConditionSkipToOrder();
			if (order_id >= at) {
				order->SetConditionSkipToOrder((VehicleOrderID)(order_id + 1));
			}
			if (order_id == cur_order_id) {
				order->SetConditionSkipToOrder((VehicleOrderID)((order_id + 1) % num));
			}
		}
		cur_order_id++;
	}
}

/** R3R: DeleteOrder 里的 conditional skip-to 左移规则，供无主排程编辑复用。 */
static void R3RAdjustConditionalSkipsForDelete(OrderList *list, VehicleOrderID sel)
{
	const VehicleOrderID num = list->GetNumOrders();
	if (num == 0) return;
	VehicleOrderID cur_order_id = 0;
	for (Order *order : list->Orders()) {
		if (order->IsType(OT_CONDITIONAL)) {
			VehicleOrderID order_id = order->GetConditionSkipToOrder();
			if (order_id >= sel) {
				order_id = std::max<VehicleOrderID>((VehicleOrderID)(order_id - 1), 0);
			}
			if (order_id == cur_order_id) {
				order_id = (VehicleOrderID)((order_id + 1) % num);
			}
			order->SetConditionSkipToOrder(order_id);
		}
		cur_order_id++;
	}
}

/**
 * R3R (第 421 轮, C-8 / E-2): insert an order into an ownerless schedule.
 *
 * Deliberately *does not* run PreInsertOrderCheck(): that function hard-requires a
 * vehicle (`v == nullptr || ... || !v->IsPrimaryVehicle()` in its first line) and checks
 * vehicle-level invariants such as "only one unbunch order per list" and "a conditional
 * order must jump to an existing order". Those are enforced again when the schedule is
 * handed to a vehicle; a loose schedule nobody runs may hold an incomplete arrangement
 * while the player is still editing it.
 *
 * @param flags operation to perform
 * @param data  target list, insertion position and the order fields to insert
 * @return the cost of this operation or an error
 */
CommandCost CmdR3RInsertLooseOrder(DoCommandFlags flags, const InsertLooseOrderCmdData &data)
{
	OrderList *const list = R3RGetEditableLooseSchedule(data.order_list);
	if (list == nullptr) return CMD_ERROR;

	/* Appending is the common case: sel_ord == INVALID_VEH_ORDER_ID (or anything past
	 * the end) means "put it at the back", exactly like CmdInsertOrder. */
	const VehicleOrderID count = list->GetNumOrders();
	const VehicleOrderID insert_at = (data.sel_ord >= count) ? count : data.sel_ord;

	Order new_order{};
	MemberPtrsTie(new_order, Order::GetCmdRefFields()) = data.new_order;

	if (flags.Test(DoCommandFlag::Execute)) {
		list->InsertOrderAt(std::move(new_order), insert_at);
		/* R3R (round 641, KI-877): 该表可能正被借用/分配/悬挂，插入必须同步推进
		 * 所有坐标持有者（与 InsertOrder() 同口径）。 */
		R3RAdjustLooseHoldersForInsert(list, insert_at);
		R3RAdjustConditionalSkipsForInsert(list, insert_at);
		/* R3R (KI-654): InsertOrder() closes a fresh coupling order with an
		 * #OT_COUPLE_END marker; an ownerless schedule has no vehicle, so the same
		 * invariant has to be restored on the bare list here. */
		R3REnsureCoupleEndOrdersInList(list, nullptr);
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * R3R (第 421 轮, C-8 / E-2): delete an order of an ownerless schedule.
 *
 * The vehicle version (DeleteOrder() at the top of this file) additionally fixes up the
 * order indices of every holder of the list and cancels loading; an ownerless list has
 * neither holders nor a loading vehicle, so this reduces to DeleteOrderAt().
 *
 * @param flags operation to perform
 * @param ol_index index of the ownerless schedule
 * @param sel_ord  order to delete
 * @return the cost of this operation or an error
 */
CommandCost CmdR3RDeleteLooseOrder(DoCommandFlags flags, uint32_t ol_index, uint16_t sel_ord)
{
	OrderList *const list = R3RGetEditableLooseSchedule(ol_index);
	if (list == nullptr) return CMD_ERROR;
	if (sel_ord >= list->GetNumOrders()) return CMD_ERROR;
	if (list->GetOrderAt(static_cast<VehicleOrderID>(sel_ord)) == nullptr) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		list->DeleteOrderAt(static_cast<VehicleOrderID>(sel_ord));
		/* R3R (round 641, KI-877): 与 DeleteOrder() 同口径，同步全部坐标持有者。 */
		R3RAdjustLooseHoldersForDelete(list, static_cast<VehicleOrderID>(sel_ord));
		R3RAdjustConditionalSkipsForDelete(list, static_cast<VehicleOrderID>(sel_ord));
		R3REnsureCoupleEndOrdersInList(list, nullptr);
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * R3R (第 421 轮, C-8 / E-2): move a block of orders inside an ownerless schedule.
 *
 * Conditional orders store the index they jump to, so those indices have to follow the
 * move; that part is not vehicle specific and is reproduced from CmdMoveOrder().
 *
 * @param flags operation to perform
 * @param ol_index index of the ownerless schedule
 * @param moving_order first order of the block to move
 * @param target_order order the block is moved in front of
 * @param count number of orders in the block
 * @return the cost of this operation or an error
 */
CommandCost CmdR3RMoveLooseOrder(DoCommandFlags flags, uint32_t ol_index, uint16_t moving_order, uint16_t target_order, uint16_t count)
{
	OrderList *const list = R3RGetEditableLooseSchedule(ol_index);
	if (list == nullptr) return CMD_ERROR;

	const VehicleOrderID order_count = list->GetNumOrders();

	/* Don't make senseless movements (same rules as CmdMoveOrder). */
	if (count == 0 || order_count <= 1 || moving_order >= order_count || target_order >= order_count || moving_order == target_order) return CMD_ERROR;

	if (moving_order < target_order) {
		if (target_order < moving_order + count) return CMD_ERROR;
	} else {
		if (moving_order + count > order_count) return CMD_ERROR;
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		list->MoveOrders(static_cast<VehicleOrderID>(moving_order), static_cast<VehicleOrderID>(target_order), count);

		auto adjust_order_idx = [&](VehicleOrderID idx) -> VehicleOrderID {
			if (idx >= order_count) return idx;
			if (idx >= moving_order && idx < moving_order + count) return target_order + (idx - moving_order);
			if (idx > moving_order && idx <= target_order) return idx - count;
			if (idx < moving_order && idx >= target_order) return idx + count;
			return idx;
		};

		/* As we move an order, the order to skip to will be 'wrong'. */
		for (VehicleOrderID i = 0; i < order_count; i++) {
			Order *const order = list->GetOrderAt(i);
			if (order != nullptr && order->IsType(OT_CONDITIONAL)) {
				order->SetConditionSkipToOrder(adjust_order_idx(order->GetConditionSkipToOrder()));
			}
		}

		/* R3R (round 641, KI-877): 同步全部坐标持有者（活表/自有书签/悬挂池槽）。 */
		R3RAdjustLooseHoldersForMove(list, static_cast<VehicleOrderID>(moving_order),
				static_cast<VehicleOrderID>(target_order), count, order_count);
		R3REnsureCoupleEndOrdersInList(list, nullptr);

		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * R3R (第 421 轮, C-8 / E-2): duplicate one order of an ownerless schedule.
 *
 * The reset of the travel timetable mirrors CmdDuplicateOrder: a copy must not inherit
 * the source order's travel timing.
 *
 * @param flags operation to perform
 * @param ol_index index of the ownerless schedule
 * @param sel_ord  order to duplicate
 * @return the cost of this operation or an error
 */
CommandCost CmdR3RDuplicateLooseOrder(DoCommandFlags flags, uint32_t ol_index, uint16_t sel_ord)
{
	OrderList *const list = R3RGetEditableLooseSchedule(ol_index);
	if (list == nullptr) return CMD_ERROR;
	if (sel_ord >= list->GetNumOrders()) return CMD_ERROR;

	const Order *const src_order = list->GetOrderAt(static_cast<VehicleOrderID>(sel_ord));
	if (src_order == nullptr) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		Order new_order(*src_order);
		new_order.SetTravelTimetabled(false);
		new_order.SetTravelTime(0);
		new_order.SetTravelFixed(false);
		new_order.SetDispatchScheduleIndex(-1);
		const VehicleOrderID dup_at = static_cast<VehicleOrderID>(sel_ord) + 1;
		list->InsertOrderAt(std::move(new_order), dup_at);
		/* R3R (round 641, KI-877): 复制也是插入，同步全部坐标持有者。 */
		R3RAdjustLooseHoldersForInsert(list, dup_at);
		R3RAdjustConditionalSkipsForInsert(list, dup_at);
		/* R3R (KI-654): duplicating a coupling order must not create an unclosed
		 * block either -- see CmdR3RInsertLooseOrder(). */
		R3REnsureCoupleEndOrdersInList(list, nullptr);
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * R3R (第 424 轮, KI-607 C-1=R2): modify one order of an ownerless schedule.
 *
 * This is the loose counterpart of CmdModifyOrder() and shares R3RModifyOrderHost()
 * with it, so both windows accept exactly the same set of parameters. Keeping one
 * implementation is deliberate: a second copy of that whitelist drifts and silently
 * rejects flags in one of the two windows (that is how KI-124 happened -- a missing
 * MOF_R3R_YARD made a dropdown do nothing without any error).
 *
 * The host is filled with `veh == nullptr`; the flags which genuinely need live
 * vehicle state (timetable clearing, separation bookkeeping) take their permissive
 * side here and are checked again when the schedule is handed to a train.
 *
 * @param flags operation to perform
 * @param ol_index index of the ownerless schedule
 * @param sel_ord  order to modify
 * @param mof what data to modify (@see ModifyOrderFlags)
 * @param data the data to modify
 * @param cargo_id cargo for MOF_CARGO_TYPE_UNLOAD / MOF_CARGO_TYPE_LOAD
 * @param text text for MOF_LABEL_TEXT
 * @return the cost of this operation or an error
 */
CommandCost CmdR3RModifyLooseOrder(DoCommandFlags flags, uint32_t ol_index, uint16_t sel_ord, ModifyOrderFlags mof, uint16_t data, CargoType cargo_id, const std::string &text)
{
	OrderList *const list = R3RGetEditableLooseSchedule(ol_index);
	if (list == nullptr) return CMD_ERROR;
	if (sel_ord >= list->GetNumOrders()) return CMD_ERROR;

	R3ROrderHost host;
	host.list = list;
	/* C-2: an order list carries no vehicle type yet, and an ownerless schedule is only
	 * offered for trains. Generic order editing (load/unload/conditions/...) is identical
	 * for all types anyway; only the vehicle-type specific flags below look at this. */
	host.vtype = VehicleType::Train;
	host.company = list->GetR3RScheduleOwner();
	host.veh = nullptr;
	return R3RModifyOrderHost(flags, host, static_cast<VehicleOrderID>(sel_ord), mof, data, cargo_id, text);
}

/**
 * R3R (第 417 轮 无主排程): a list which has just lost its last user becomes ownerless.
 *
 * Ownerless lists are never registered in any destination reference list -- that is
 * what OrderList::Initialize(nullptr) guarantees, and OrderList::FreeChain() /
 * RemoveOrder() rely on it (they only unregister while a first_shared exists). So the
 * transition "owned -> ownerless" has to unregister the destinations itself, otherwise
 * every assignment leaks one reference count per order on stations and waypoints.
 */
static void R3RMakeOrderListOwnerless(OrderList *list, VehicleType type, Owner owner)
{
	if (list == nullptr || list->GetFirstSharedVehicle() != nullptr || list->GetNumVehicles() != 0) return;
	for (const Order *o : list->Orders()) UnregisterOrderDestination(o, type, owner);
}

/**
 * R3R (第 417 轮 排程池): re-point a vehicle's schedule pointer (`Vehicle::orders`)
 * at another order list. The list itself is never copied and never moved: after this
 * command the vehicle and every other vehicle already using the target list run that
 * very same list (sharing it natively), while the previously used list is left in the
 * pool. When the vehicle was its last user the old list simply becomes ownerless, so
 * the player does not lose the schedule they were running.
 *
 * @param veh_index Index of the vehicle whose schedule pointer is changed.
 * @param ol_index  Index of the schedule (OrderList) to point the vehicle at.
 */
CommandCost CmdR3RAssignSchedule(DoCommandFlags flags, uint32_t veh_index, uint32_t ol_index)
{
	if (!Vehicle::IsValidID(VehicleID(veh_index))) return CMD_ERROR;
	if (!OrderList::IsValidID(OrderListID(ol_index))) return CMD_ERROR;

	Vehicle *const v = Vehicle::Get(VehicleID(veh_index));
	OrderList *const list = OrderList::GetIfValid(OrderListID(ol_index));
	if (v == nullptr || list == nullptr) return CMD_ERROR;

	/* Anti-crash guards: only the primary vehicle of a consist owns the schedule
	 * pointer. */
	if (!IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (第 418 轮 排程池): the ownership check above only covers the train. A train
	 * may only be pointed at a schedule of another company while that schedule is
	 * public (C-5), otherwise a shared list would leak between companies. */
	if (!R3RScheduleAccessibleBy(list, R3RGetChainControlOwner(v))) return CMD_ERROR;

	/* Anti-crash guard: the native game shares order lists only between vehicles of
	 * the same type (see CmdShareVehicleOrders), and an order list built for one type
	 * may not be executable by another (e.g. an aircraft order with a hangar flag). */
	const Vehicle *const first_shared = list->GetFirstSharedVehicle();
	if (first_shared != nullptr && first_shared->type != v->type) return CMD_ERROR;

	/* R3R (第 654 轮, 五层排程模型): 玩家口径 C-1/C-2/C-4 ——
	 * 「分配排程」作用于链的**控制段**，把指定排程设为控制段的「分配得排程」；
	 * 正执行排程 = 分配得非空则分配得，否则自有，链头的链执行排程随控制段的正执行
	 * 同步。**不改写**任何段的自有排程（orders），也不拆借用得层。 */
	if (v->type == VehicleType::Train) {
		Train *const chain = Train::From(v->First());
		Train *const control = R3RGetChainControlSegmentOf(v);
		if (chain == nullptr || control == nullptr) return CMD_ERROR;
		if (control->r3r_assigned_orders == list) return CommandCost();
		if (flags.Test(DoCommandFlag::Execute)) {
			/* R3R (KI-654): 修复旧档/编辑留下的未闭合挂接块，保证分配得表可执行。 */
			R3REnsureCoupleEndOrdersInList(list, nullptr);
			R3RApplyControlAssignedSchedule(chain, list, "assign");
			InvalidateWindowClassesData(WindowClass::DepartureBoard);
		}
		return CommandCost();
	}

	/* 非列车的载具未纳入五层模型，保留旧的自有排程换指行为（原样）。 */
	if (v->r3r_orders_borrowed || v->orders_backup != nullptr || v->IsR3RFollower()) return CMD_ERROR;
	if (v->orders == list) return CommandCost();

	if (flags.Test(DoCommandFlag::Execute)) {
		/* Detach from the old list. The old list is deliberately kept in the pool; it
		 * becomes ownerless when this vehicle was its last user. */
		if (v->orders != nullptr) {
			OrderList *const old = v->orders;
			const VehicleType old_type = v->type;
			const Owner old_owner = v->owner;
			if (old->GetNumVehicles() > 1 || v->PreviousShared() != nullptr || v->NextShared() != nullptr) {
				v->RemoveFromShared();
			} else {
				old->RemoveVehicle(v);
			}
			v->orders = nullptr;
			R3RMakeOrderListOwnerless(old, old_type, old_owner);
		}

		/* The order indices of the old list mean nothing in the new one. */
		v->cur_implicit_order_index = 0;
		v->cur_real_order_index = 0;
		v->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
		v->current_order.Free();
		if (v->type == VehicleType::Train) Train::From(v)->lookahead.reset();
		v->ResetDepotUnbunching();
		v->StopSeparation();

		/* R3R (KI-654): repair unclosed coupling blocks before adopting the list. */
		R3REnsureCoupleEndOrdersInList(list, nullptr);

		v->orders = list;
		if (list->GetFirstSharedVehicle() == nullptr) {
			list->Initialize(v);
		} else {
			v->AddToShared(list->GetFirstSharedVehicle());
		}

		DeleteOrderWarnings(v);
		InvalidateWindowClassesData(WindowClass::DepartureBoard);
	}
	return CommandCost();
}

/**
 * R3R (第 418 轮 排程池): rename a schedule.
 *
 * The name is metadata of the order list, not of the vehicle, so every vehicle running
 * that schedule sees the new name at once. Only the owning company may rename it.
 *
 * @param ol_index Index of the schedule (OrderList) to rename.
 * @param name     New name, empty to fall back to the automatic label.
 */
CommandCost CmdR3RRenameSchedule(DoCommandFlags flags, uint32_t ol_index, const std::string &name)
{
	if (name.size() > R3R_SCHEDULE_NAME_MAX_BYTES) return CMD_ERROR;

	OrderList *const list = OrderList::GetIfValid(OrderListID(ol_index));
	if (list == nullptr) return CMD_ERROR;
	if (!R3RScheduleEditableBy(list, _current_company)) return CMD_ERROR;

	/* 第 428 轮 (KI-622): 排程名在本存档里唯一 —— 调度池、排程窗口、车辆列表
	 * 都只拿名字当标识，重名会让玩家无法分辨自己选的是哪一份表。空名字例外
	 * （空 = 自动标签，允许很多份）。比较区分大小写，与显示一致。 */
	if (!name.empty()) {
		for (const OrderList *other : OrderList::Iterate()) {
			if (other == list) continue;
			if (other->GetR3RScheduleName() == name) return CommandCost(STR_ERROR_R3R_SCHEDULE_NAME_TAKEN);
		}
	}

	if (flags.Test(DoCommandFlag::Execute)) {
		list->SetR3RScheduleName(name);
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * R3R (第 418 轮 排程池): publish a schedule, or make it private again.
 *
 * A public schedule may be run by the trains of every company (C-5): another company
 * may point its own trains at it and may register it in the dispatch pool of its own
 * stations. Editing the orders, renaming and un-publishing stay with the owner.
 *
 * @param ol_index    Index of the schedule (OrderList) to change.
 * @param make_public True to publish it, false to make it private again.
 */
CommandCost CmdR3RSetSchedulePublic(DoCommandFlags flags, uint32_t ol_index, bool make_public)
{
	OrderList *const list = OrderList::GetIfValid(OrderListID(ol_index));
	if (list == nullptr) return CMD_ERROR;
	if (!R3RScheduleEditableBy(list, _current_company)) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		list->SetR3RSchedulePublic(make_public);
		InvalidateWindowClassesData(WindowClass::R3RSchedule);
		InvalidateWindowClassesData(WindowClass::R3RScheduleEditor);
	}
	return CommandCost();
}

/**
 * Checks if a vehicle has a depot in its order list.
 * @return True iff at least one order is a depot order.
 */
bool Vehicle::HasDepotOrder() const
{
	for (const Order *order : this->Orders()) {
		if (order->IsType(OT_GOTO_DEPOT)) return true;
	}

	return false;
}

/**
 * Delete all orders from a vehicle
 * @param v                   Vehicle whose orders to reset
 * @param keep_orderlist      If true, do not free the order list, only empty it.
 * @param reset_order_indices If true, reset cur_implicit_order_index and cur_real_order_index
 *                            and cancel the current full load order (if the vehicle is loading).
 *                            If false, _you_ have to make sure the order indices are valid after
 *                            your messing with them!
 */
void DeleteVehicleOrders(Vehicle *v, bool keep_orderlist, bool reset_order_indices)
{
	DeleteOrderWarnings(v);
	InvalidateWindowClassesData(WindowClass::DepartureBoard);

	extern void UpdateDeparturesWindowVehicleFilter(const OrderList *order_list, bool remove);

	/* R3R (couple priority, route A): this vehicle is executing a schedule that is
	 * BORROWED from another segment of its consist (the consist's command owner).
	 * The owner still holds the pointer and the borrow is deliberately not a shared
	 * order list, so IsOrderListShared() is false here -- freeing v->orders would
	 * destroy the owner's schedule and leave it dangling. Give the borrow back and
	 * delete this vehicle's own schedule instead.
	 * Exception: a borrow which was saved and loaded comes back as a native *shared*
	 * order list (both vehicles reference the same loaded list), so this vehicle is
	 * then a member of that shared chain and must leave it through RemoveFromShared()
	 * below -- detaching the pointer here would leave the other members chained to a
	 * vehicle which is about to be destroyed. */
	const bool r3r_borrow_is_shared = v->orders != nullptr && v->orders->IsShared() &&
			(v->PreviousShared() != nullptr || v->FirstShared() == v);
	if (v->IsR3RFollower()) {
		/* R3R (KI-465 修法 D): the borrow is expressed by the follow pointer only; `orders`
		 * still points at this vehicle's own list. Dropping the follow pointer is all that
		 * is needed -- replacing `orders` by `orders_backup` (the pre-D layout) would throw
		 * away the vehicle's own list and leave no holder for it. */
		v->r3r_follow_orders = nullptr;
		v->r3r_follow_owner = VehicleID::Invalid();
	} else if (v->r3r_orders_borrowed && !r3r_borrow_is_shared && v->orders_backup != nullptr) {
		/* Legacy layout (savegames written before 修法 D): the borrowed list sits in
		 * `orders` and the vehicle's own list was parked in `orders_backup`. */
		v->orders = v->orders_backup;
		v->orders_backup = nullptr;
		v->orders_backup_real_index = INVALID_VEH_ORDER_ID;
		v->orders_backup_implicit_index = INVALID_VEH_ORDER_ID;
	}
	v->r3r_orders_borrowed = false;

	if (v->IsOrderListShared() && r3r_borrow_is_shared) {
		/* Remove ourself from the shared order list. */
		UpdateDeparturesWindowVehicleFilter(v->orders, false);
		v->RemoveFromShared();
		v->orders = nullptr;
	} else if (v->IsOrderListShared()) {
		/* R3R (第 540 轮, KI-759): `orders` 指着一张**共享**表，但这辆车不在环上
		 * （`previous_shared == nullptr` 且 `first_shared != v`）。
		 *
		 * 现场（`crash-20261206T163755Z.log`，发行版 v1.0.9，与朋友联机）：
		 *   `Vehicle::RemoveFromShared (:4812)` ← `DeleteVehicleOrders (:4841)`
		 *   ← `PreDestructor (:1275)` ← `DeleteLastWagon (:21802)`，
		 *   `C0000005` **write**，故障地址 `0x68`（空基址 + `next_shared` 偏移）。
		 *
		 * `:4812` 写的是 `this->previous_shared->next_shared`，进入条件是 `!were_first`；
		 * 而 `were_first` 来自 `FirstShared()`（即 `orders->first_shared`）。只要这辆车的
		 * `orders` 指着**别人的**表，两边就会同时成立：`FirstShared()` 返回人家，
		 * `previous_shared` 仍是空 ⇒ 空指针写。
		 *
		 * 这类状态只有 R3R 的借用/直接赋值能造出来（原生 `AddToShared()` 三个指针
		 * 一起接）。此时正确的动作是**只摘指针**：表归真正的主人，既不能
		 * `RemoveFromShared()`（会崩），也不能 `FreeChain()`（会毁掉别人的排程）。 */
		v->orders = nullptr;
	} else {
		CloseWindowById(GetWindowClassForVehicleType(v->type), VehicleListIdentifier(VehicleListType::VehicleSharedOrders, v->type, v->owner, v->index).ToWindowNumber());
		if (v->orders != nullptr) {
			OrderList *ol = v->orders;
			/* R3R: another vehicle of the consist may still be running this very list
			 * (couple-priority borrow, see R3RFindOrderListReferrer). Hand it over
			 * instead of destroying it, otherwise that vehicle is left with a dangling
			 * orders pointer -- which is what crashed previously. */
			if (R3RFindOrderListReferrer(ol, v) != nullptr) {
				/* Another vehicle still runs this list: hand it over. FreeChain()
				 * repeats the check, returns without destroying the list and re-points
				 * the shared registration (first_shared) at a vehicle which still
				 * uses it -- the registration may name this dying vehicle. */
				v->orders = nullptr;
				ol->FreeChain(false);
			} else if (keep_orderlist) {
				/* Remove the orders, but keep the (now empty) order list. */
				ol->FreeChain(true);
			} else {
				/* Remove the orders */
				UpdateDeparturesWindowVehicleFilter(ol, true);
				v->orders = nullptr;
				ol->FreeChain(false);
			}
		}
	}

	/* Unbunching data is no longer valid. */
	v->ResetDepotUnbunching();

	if (reset_order_indices) {
		v->cur_implicit_order_index = v->cur_real_order_index = 0;
		v->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
		if (v->current_order.IsAnyLoadingType()) {
			CancelLoadingDueToDeletedOrder(v);
		}
	}

	/* R3R (couple priority, route A): a vehicle about to be destroyed may still be
	 * the registered first_shared of a *live* order list which it no longer
	 * references through orders/orders_backup. The borrow moves the pointer away
	 * from it and never touches the registration, so every path above (and
	 * OrderList::FreeChain()) is unreachable for that list: this vehicle looks like
	 * it owns nothing, while the list itself stays alive because another vehicle of
	 * the consist is running it. The registration would then keep naming this
	 * vehicle after it has been returned to the pool, and the next reader dies on
	 * the poison pointer (DeleteStaleLinks -> GetFirstSharedVehicle()->index,
	 * crash-20260917T130637Z.log).
	 *
	 * Re-point those registrations here, now, while this vehicle is still valid:
	 * with this vehicle detached (orders/orders_backup are null on that path),
	 * FreeChain() hands the list over to a vehicle which still runs it, and only
	 * destroys the list when nobody does. Collect first -- FreeChain() may delete
	 * the list, which would invalidate the pool iterator.
	 *
	 * No CleaningPool() guard is needed: Vehicle::PreDestructor() bails out early
	 * while a pool is being cleaned, so this function is never reached then. */
	std::vector<OrderList *> r3r_dead_registered;
	for (OrderList *ol : OrderList::Iterate()) {
		if (ol->GetFirstSharedVehicle() != v) continue;
		if (ol == v->orders || ol == v->orders_backup) continue; // handled above, or by PreDestructor()
		r3r_dead_registered.push_back(ol);
	}
	for (OrderList *ol : r3r_dead_registered) {
		if (R3RFindOrderListReferrer(ol, v) == nullptr) UpdateDeparturesWindowVehicleFilter(ol, true);
		ol->FreeChain(false);
	}
}

/**
 * Delete all orders from a vehicle, without unsharing orders or freeing order lists
 * @param v                   Vehicle whose orders to reset
 * @param reset_order_indices If true, reset cur_implicit_order_index and cur_real_order_index
 *                            and cancel the current full load order (if the vehicle is loading).
 *                            If false, _you_ have to make sure the order indices are valid after
 *                            your messing with them!
 */
static void ClearVehicleOrders(Vehicle *v, bool reset_order_indices = true)
{
	/* R3R (KI-465 修法 D): the order list to clear is the one the vehicle actually
	 * runs. FreeChain(true) only drops the orders and keeps the shell, so clearing a
	 * borrowed list (which still has its real owner as a holder) stays safe. */
	OrderList *const clear_ol = v->GetEffectiveOrders();
	if (clear_ol == nullptr) return;

	DeleteOrderWarnings(v->FirstShared());
	InvalidateWindowClassesData(WindowClass::DepartureBoard);
	clear_ol->FreeChain(true);

	for (Vehicle *u = v->FirstShared(); u != nullptr; u = u->NextShared()) {
		/* Unbunching data is no longer valid. */
		u->ResetDepotUnbunching();

		if (reset_order_indices) {
			u->cur_implicit_order_index = u->cur_real_order_index = 0;
			u->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
			if (u->current_order.IsAnyLoadingType()) {
				CancelLoadingDueToDeletedOrder(u);
			}
		}
	}
}

/**
 * Clamp the service interval to the correct min/max. The actual min/max values
 * depend on whether it's in days, minutes, or percent.
 * @param interval The proposed service interval.
 * @param ispercent Whether the interval is a percent.
 * @return The service interval clamped to use the chosen units.
 */
uint16_t GetServiceIntervalClamped(int interval, bool ispercent)
{
	/* Service intervals are in percents. */
	if (ispercent) return Clamp(interval, MIN_SERVINT_PERCENT, MAX_SERVINT_PERCENT);

	/* Service intervals are in minutes. */
	if (EconTime::UsingWallclockUnits(_game_mode == GameMode::Menu)) return Clamp(interval, MIN_SERVINT_MINUTES, MAX_SERVINT_MINUTES);

	/* Service intervals are in days. */
	return Clamp(interval, MIN_SERVINT_DAYS, MAX_SERVINT_DAYS);
}

/**
 *
 * Check if a vehicle has any valid orders.
 * @param v The vehicle to check.
 * @return \c false iff there are no valid orders.
 * @note Conditional orders are not considered valid destination orders
 */
static bool CheckForValidOrders(const Vehicle *v)
{
	for (const Order *order : v->Orders()) {
		switch (order->GetType()) {
			case OT_GOTO_STATION:
			case OT_GOTO_WAYPOINT:
				return true;

			case OT_GOTO_DEPOT:
				if ((order->GetDepotActionType() & ODATFB_NEAREST_DEPOT) == 0) return true;
				break;

			default:
				break;
		}
	}

	return false;
}

/**
 * Compare the variable and value based on the given comparator.
 * @param occ The comparator to use.
 * @param variable The first parameter of the comparison.
 * @param value The second parameter.
 * @return The result of the comparator on the variable and value.
 */
bool OrderConditionCompare(OrderConditionComparator occ, int variable, int value)
{
	switch (occ) {
		case OrderConditionComparator::Equal:      return variable == value;
		case OrderConditionComparator::NotEqual:  return variable != value;
		case OrderConditionComparator::LessThan:   return variable <  value;
		case OrderConditionComparator::LessThanOrEqual: return variable <= value;
		case OrderConditionComparator::MoreThan:   return variable >  value;
		case OrderConditionComparator::MoreThanOrEqual: return variable >= value;
		case OrderConditionComparator::IsTrue:     return variable != 0;
		case OrderConditionComparator::IsFalse:    return variable == 0;
		default: NOT_REACHED();
	}
}

/* Get the number of free (train) platforms in a station.
 * @param st_id The StationID of the station.
 * @return The number of free train platforms.
 */
static uint16_t GetFreeStationPlatforms(StationID st_id)
{
	assert(Station::IsValidID(st_id));
	const Station *st = Station::Get(st_id);
	if (!st->facilities.Test(StationFacility::Train)) return 0;
	bool is_free;
	TileIndex t2;
	uint16_t counter = 0;
	for (TileIndex t1 : st->train_station) {
		if (st->TileBelongsToRailStation(t1)) {
			/* We only proceed if this tile is a track tile and the north(-east/-west) end of the platform */
			if (IsCompatibleTrainStationTile(t1 + TileOffsByDiagDir(GetRailStationAxis(t1) == Axis::X ? DiagDirection::NE : DiagDirection::NW), t1) || IsStationTileBlocked(t1)) continue;
			is_free = true;
			t2 = t1;
			do {
				if (GetStationReservationTrackBits(t2)) {
					is_free = false;
					break;
				}
				t2 += TileOffsByDiagDir(GetRailStationAxis(t1) == Axis::X ? DiagDirection::SW : DiagDirection::SE);
			} while (IsCompatibleTrainStationTile(t2, t1));
			if (is_free) counter++;
		}
	}
	return counter;
}

bool EvaluateDispatchSlotConditionalOrderVehicleRecord(const Order *order, const LastDispatchRecord &record)
{
	bool value = false;
	switch ((OrderDispatchConditionModes)GB(order->GetConditionValue(), ODCB_MODE_START, ODCB_MODE_COUNT)) {
		case ODCM_FIRST_LAST:
			if (HasBit(order->GetConditionValue(), ODFLCB_LAST_SLOT)) {
				value = HasBit(record.record_flags, LastDispatchRecord::RF_LAST_SLOT);
			} else {
				value = HasBit(record.record_flags, LastDispatchRecord::RF_FIRST_SLOT);
			}
			break;

		case OCDM_TAG: {
			uint8_t tag = (uint8_t)GB(order->GetConditionValue(), ODFLCB_TAG_START, ODFLCB_TAG_COUNT);
			value = HasBit(record.slot_flags, DispatchSlot::SDSF_FIRST_TAG + tag);
			break;
		}

		case OCDM_ROUTE_ID: {
			uint16_t route_id = order->GetXData2Low();
			value = (record.route_id == route_id);
			break;
		}
	}

	return OrderConditionCompare(order->GetConditionComparator(), value ? 1 : 0, 0);
}

const LastDispatchRecord *GetVehicleLastDispatchRecord(const Vehicle *v, uint16_t schedule_index)
{
	auto iter = v->dispatch_records.find(schedule_index);
	if (iter != v->dispatch_records.end()) return &(iter->second);

	return nullptr;
}

OrderConditionEvalResult EvaluateDispatchSlotConditionalOrder(const Order *order, std::span<const DispatchSchedule> schedules, StateTicks state_ticks, GetVehicleLastDispatchRecordFunctor get_vehicle_record)
{
	OrderConditionEvalResult::Type result_type = OrderConditionEvalResult::Type::Certain;

	uint16_t schedule_index = order->GetConditionDispatchScheduleID();
	if (schedule_index >= schedules.size()) return OrderConditionEvalResult(false, result_type);
	const DispatchSchedule &sched = schedules[schedule_index];

	const OrderDispatchConditionSources src = (OrderDispatchConditionSources)GB(order->GetConditionValue(), ODCB_SRC_START, ODCB_SRC_COUNT);
	if (src == ODCS_VEH) {
		/* Don't set predicted for vehicle record tests */

		const LastDispatchRecord *record = get_vehicle_record(schedule_index);
		if (record == nullptr) return OrderConditionEvalResult(OrderConditionCompare(order->GetConditionComparator(), 0, 0), result_type);

		return OrderConditionEvalResult(EvaluateDispatchSlotConditionalOrderVehicleRecord(order, *record), result_type);
	}

	if (sched.GetScheduledDispatch().empty()) return OrderConditionEvalResult(false, result_type);

	result_type = OrderConditionEvalResult::Type::Predicted;

	int32_t offset;
	switch (src) {
		case ODCS_LAST: {
			int32_t last = sched.GetScheduledDispatchLastDispatch();
			if (last == INVALID_SCHEDULED_DISPATCH_OFFSET) {
				/* No last dispatched */
				return OrderConditionEvalResult(OrderConditionCompare(order->GetConditionComparator(), 0, 0), result_type);
			}
			if (last < 0) {
				last += sched.GetScheduledDispatchDuration() * (1 + (-last / sched.GetScheduledDispatchDuration()));
			}
			offset = last % sched.GetScheduledDispatchDuration();
			break;
		}

		case ODCS_NEXT: {
			StateTicks slot = GetScheduledDispatchTime(sched, state_ticks).first;
			if (slot == INVALID_STATE_TICKS) {
				/* No next dispatch */
				return OrderConditionEvalResult(OrderConditionCompare(order->GetConditionComparator(), 0, 0), result_type);
			}
			offset = (slot - sched.GetScheduledDispatchStartTick()).base() % sched.GetScheduledDispatchDuration();
			break;
		}

		default:
			NOT_REACHED();
	}

	bool value = false;
	switch ((OrderDispatchConditionModes)GB(order->GetConditionValue(), ODCB_MODE_START, ODCB_MODE_COUNT)) {
		case ODCM_FIRST_LAST:
			if (HasBit(order->GetConditionValue(), ODFLCB_LAST_SLOT)) {
				value = (offset == (int32_t)sched.GetScheduledDispatch().back().offset);
			} else {
				value = (offset == (int32_t)sched.GetScheduledDispatch().front().offset);
			}
			break;

		case OCDM_TAG: {
			uint8_t tag = (uint8_t)GB(order->GetConditionValue(), ODFLCB_TAG_START, ODFLCB_TAG_COUNT);
			for (const DispatchSlot &slot : sched.GetScheduledDispatch()) {
				if (offset == (int32_t)slot.offset) {
					value = HasBit(slot.flags, DispatchSlot::SDSF_FIRST_TAG + tag);
					break;
				}
			}
			break;
		}

		case OCDM_ROUTE_ID: {
			uint16_t route_id = order->GetXData2Low();
			for (const DispatchSlot &slot : sched.GetScheduledDispatch()) {
				if (offset == (int32_t)slot.offset) {
					value = (slot.route_id == route_id);
					break;
				}
			}
			break;
		}
	}

	return OrderConditionEvalResult(OrderConditionCompare(order->GetConditionComparator(), value ? 1 : 0, 0), result_type);
}

static TraceRestrictVehicleTemporarySlotMembershipState _pco_deferred_slot_membership;
static btree::btree_map<TraceRestrictCounterID, int32_t> _pco_deferred_counter_values;
static btree::btree_map<Order *, int8_t> _pco_deferred_original_percent_cond;

static bool ExecuteVehicleInSlotOrderCondition(const Vehicle *v, TraceRestrictSlot *slot, ProcessConditionalOrderMode mode, bool acquire)
{
	bool occupant;
	if (mode == PCO_DEFERRED && _pco_deferred_slot_membership.IsValid()) {
		occupant = _pco_deferred_slot_membership.IsInSlot(slot->index);
	} else {
		occupant = slot->IsOccupant(v->index);
	}
	if (acquire) {
		if (!occupant && mode == PCO_EXEC) {
			occupant = slot->Occupy(v);
		}
		if (!occupant && mode == PCO_DEFERRED) {
			occupant = slot->OccupyDryRun(v->index);
			if (occupant) {
				_pco_deferred_slot_membership.Initialise(v);
				_pco_deferred_slot_membership.AddSlot(slot->index);
			}
		}
	}
	return occupant;
}

bool EvaluateTimetableStateConditionalOrder(const Order *order, int lateness)
{
	dbg_assert(order->GetConditionVariable() == OrderConditionVariable::Timetable);

	int tt_value = 0;
	switch (static_cast<OrderTimetableConditionMode>(order->GetConditionValue())) {
		case OTCM_LATENESS:
			tt_value = lateness;
			break;

		case OTCM_EARLINESS:
			tt_value = -lateness;
			break;

		default:
			break;
	}

	return OrderConditionCompare(order->GetConditionComparator(), tt_value, order->GetXData());
}

/**
 * Process a conditional order and determine the next order.
 * @param order the order the vehicle currently has
 * @param v the vehicle to update
 * @param mode whether this is a dry-run so do not execute side-effects, or if side-effects are deferred
 * @return index of next order to jump to, or INVALID_VEH_ORDER_ID to use the next order
 */
VehicleOrderID ProcessConditionalOrder(const Order *order, const Vehicle *v, ProcessConditionalOrderMode mode)
{
	if (order->GetType() != OT_CONDITIONAL) return INVALID_VEH_ORDER_ID;

	bool skip_order = false;
	OrderConditionComparator occ = order->GetConditionComparator();
	uint16_t value = order->GetConditionValue();

	// OrderConditionCompare ignores the last parameter for occ == OrderConditionComparator::IsTrue or occ == OrderConditionComparator::IsFalse.
	switch (order->GetConditionVariable()) {
		case OrderConditionVariable::LoadPercentage:      skip_order = OrderConditionCompare(occ, CalcPercentVehicleFilled(v, nullptr), value); break;
		case OrderConditionVariable::CargoLoadPercentage: skip_order = OrderConditionCompare(occ, CalcPercentVehicleFilledOfCargo(v, (CargoType)value), order->GetXData()); break;
		case OrderConditionVariable::Reliability:         skip_order = OrderConditionCompare(occ, ToPercent16(v->reliability),       value); break;
		case OrderConditionVariable::MaxReliability:      skip_order = OrderConditionCompare(occ, ToPercent16(v->GetEngine()->reliability),   value); break;
		case OrderConditionVariable::MaxSpeed:            skip_order = OrderConditionCompare(occ, v->GetDisplayMaxSpeed() * 10 / 16, value); break;
		case OrderConditionVariable::Age:                 skip_order = OrderConditionCompare(occ, DateDeltaToYearDelta(v->age).base(), value); break;
		case OrderConditionVariable::RequiresService:     skip_order = OrderConditionCompare(occ, v->NeedsServicing(),               value); break;
		case OrderConditionVariable::RemainingLifetime:   skip_order = OrderConditionCompare(occ, std::max(DateDeltaToYearDelta(v->max_age - v->age + DAYS_IN_LEAP_YEAR - 1).base(), 0), value); break;
		case OrderConditionVariable::DrivingBackwards:    skip_order = OrderConditionCompare(occ, v->type == VehicleType::Train && (Train::From(v)->tcache.cached_tflags & TCF_NO_DRIVING_CAB), value); break;
		case OrderConditionVariable::Unconditionally:     skip_order = true; break;
		case OrderConditionVariable::CargoWaiting: {
			StationID next_station = order->GetConditionStationID();
			if (Station::IsValidID(next_station)) skip_order = OrderConditionCompare(occ, (Station::Get(next_station)->goods[value].CargoAvailableCount() > 0), value);
			break;
		}
		case OrderConditionVariable::CargoWaitingAmount: {
			StationID next_station = order->GetConditionStationID();
			if (Station::IsValidID(next_station)) {
				if (!order->HasConditionViaStation()) {
					skip_order = OrderConditionCompare(occ, Station::Get(next_station)->goods[value].CargoAvailableCount(), order->GetXDataLow());
				} else {
					skip_order = OrderConditionCompare(occ, Station::Get(next_station)->goods[value].CargoAvailableViaCount(order->GetConditionViaStationID()), order->GetXDataLow());
				}
			}
			break;
		}
		case OrderConditionVariable::CargoWaitingAmountPercentage: {
			StationID next_station = order->GetConditionStationID();
			if (Station::IsValidID(next_station)) {
				const bool refit_mode = HasBit(order->GetXData2(), 16);
				const CargoType cargo = static_cast<CargoType>(value);
				uint32_t waiting;
				if (!order->HasConditionViaStation()) {
					waiting = Station::Get(next_station)->goods[cargo].CargoAvailableCount();
				} else {
					waiting = Station::Get(next_station)->goods[cargo].CargoAvailableViaCount(order->GetConditionViaStationID());
				}

				uint32_t veh_capacity = 0;
				for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
					if (u->cargo_type == cargo) {
						veh_capacity += u->cargo_cap;
					} else if (refit_mode) {
						const Engine *e = Engine::Get(u->engine_type);
						if (!e->info.refit_mask.Test(cargo)) {
							continue;
						}

						/* Back up the vehicle's cargo type */
						const CargoType temp_cid = u->cargo_type;
						const uint8_t temp_subtype = u->cargo_subtype;

						const_cast<Vehicle *>(u)->cargo_type = static_cast<CargoType>(value);
						if (e->refit_capacity_values == nullptr || !(e->callbacks_used & SGCU_REFIT_CB_ALL_CARGOES) || cargo == e->GetDefaultCargoType() || (e->type == VehicleType::Aircraft && IsCargoInClass(cargo, CargoClass::Passengers))) {
							/* This can be omitted when the refit capacity values are already determined, and the capacity is definitely from the refit callback */
							const_cast<Vehicle *>(u)->cargo_subtype = GetBestFittingSubType(u, const_cast<Vehicle *>(u), cargo);
						}

						veh_capacity += e->DetermineCapacity(u, nullptr); // special mail handling for aircraft is not required here

						/* Restore the original cargo type */
						const_cast<Vehicle *>(u)->cargo_type = temp_cid;
						const_cast<Vehicle *>(u)->cargo_subtype = temp_subtype;
					}
				}
				uint32_t percentage = order->GetXDataLow();
				uint32_t threshold = static_cast<uint32_t>(((uint64_t)veh_capacity * percentage) / 100);

				skip_order = OrderConditionCompare(occ, waiting, threshold);
			}
			break;
		}
		case OrderConditionVariable::CargoAcceptance: {
			StationID next_station = order->GetConditionStationID();
			if (Station::IsValidID(next_station)) skip_order = OrderConditionCompare(occ, Station::Get(next_station)->goods[value].status.Test(GoodsEntry::State::Acceptance), value);
			break;
		}
		case OrderConditionVariable::SlotOccupancy: {
			TraceRestrictSlotID slot_id{order->GetXDataLow()};
			TraceRestrictSlot* slot = TraceRestrictSlot::GetIfValid(slot_id);
			if (slot != nullptr) {
				size_t count = slot->occupants.size();
				if (mode == PCO_DEFERRED && _pco_deferred_slot_membership.IsValid()) {
					count += _pco_deferred_slot_membership.GetSlotOccupancyDelta(slot_id);
				}
				bool result;
				if (occ == OrderConditionComparator::Equal || occ == OrderConditionComparator::NotEqual) {
					occ = (occ == OrderConditionComparator::Equal) ? OrderConditionComparator::IsTrue : OrderConditionComparator::IsFalse;
					result = (count == 0);
				} else {
					result = (count >= slot->max_occupancy);
				}
				skip_order = OrderConditionCompare(occ, result, value);
			}
			break;
		}
		case OrderConditionVariable::VehicleInSlot: {
			TraceRestrictSlot *slot = TraceRestrictSlot::GetIfValid(order->GetXData());
			if (slot != nullptr) {
				bool acquire = false;
				if (occ == OrderConditionComparator::Equal || occ == OrderConditionComparator::NotEqual) {
					acquire = true;
					occ = (occ == OrderConditionComparator::Equal) ? OrderConditionComparator::IsTrue : OrderConditionComparator::IsFalse;
				}
				bool occupant = ExecuteVehicleInSlotOrderCondition(v, slot, mode, acquire);
				skip_order = OrderConditionCompare(occ, occupant, value);
			}
			break;
		}
		case OrderConditionVariable::VehicleInSlotGroup: {
			TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(order->GetXData());
			if (sg != nullptr) {
				bool occupant = false;
				if (mode == PCO_EXEC) {
					/* Use vehicle slot membership */
					occupant = TraceRestrictIsVehicleInSlotGroup(sg, v->owner, v);
				} else {
					/* Slow(er) path */
					bool check_owner = (sg->owner != v->owner);
					for (TraceRestrictSlotID slot_id : sg->contained_slots) {
						TraceRestrictSlot *slot = TraceRestrictSlot::Get(slot_id);
						if (check_owner && !slot->flags.Test(TraceRestrictSlot::Flag::Public)) {
							continue;
						}
						if (ExecuteVehicleInSlotOrderCondition(v, slot, mode, false)) {
							occupant = true;
							break;
						}
					}
				}
				skip_order = OrderConditionCompare(occ, occupant, value);
			}
			break;
		}
		case OrderConditionVariable::FreePlatforms: {
			StationID next_station = order->GetConditionStationID();
			if (Station::IsValidID(next_station)) skip_order = OrderConditionCompare(occ, GetFreeStationPlatforms(next_station), value);
			break;
		}
		case OrderConditionVariable::Percent: {
			/* get a non-const reference to the current order */
			Order *ord = const_cast<Order *>(order);
			if (mode == PCO_DEFERRED) {
				_pco_deferred_original_percent_cond.insert({ ord, ord->GetJumpCounter() });
			}
			skip_order = ord->UpdateJumpCounter((uint8_t)value, mode == PCO_DRY_RUN);
			break;
		}
		case OrderConditionVariable::CounterValue: {
			const TraceRestrictCounter* ctr = TraceRestrictCounter::GetIfValid(order->GetXDataHigh());
			if (ctr != nullptr) {
				int32_t value = ctr->value;
				if (mode == PCO_DEFERRED) {
					auto iter = _pco_deferred_counter_values.find(ctr->index);
					if (iter != _pco_deferred_counter_values.end()) value = iter->second;
				}
				skip_order = OrderConditionCompare(occ, value, order->GetXDataLow());
			}
			break;
		}
		case OrderConditionVariable::TimeDate: {
			skip_order = OrderConditionCompare(occ, GetTraceRestrictTimeDateValue(static_cast<TraceRestrictTimeDateValueField>(value)), order->GetXData());
			break;
		}
		case OrderConditionVariable::Timetable: {
			skip_order = EvaluateTimetableStateConditionalOrder(order, v->lateness_counter);
			break;
		}
		case OrderConditionVariable::DispatchSlot: {
			auto get_vehicle_records = [&](uint16_t schedule_index) -> const LastDispatchRecord * {
				return GetVehicleLastDispatchRecord(v, schedule_index);
			};
			skip_order = EvaluateDispatchSlotConditionalOrder(order, v->GetEffectiveOrders()->GetScheduledDispatchScheduleSet(), _state_ticks, get_vehicle_records).GetResult();
			break;
		}
		default: NOT_REACHED();
	}

	return skip_order ? order->GetConditionSkipToOrder() : (VehicleOrderID)INVALID_VEH_ORDER_ID;
}

/* FlushAdvanceOrderIndexDeferred must be called after calling this */
VehicleOrderID AdvanceOrderIndexDeferred(const Vehicle *v, VehicleOrderID index)
{
	const auto num_orders = v->GetNumOrders();
	const uint max_depth = std::min<uint>(32, num_orders);
	uint depth = 0;

	do {
		/* Wrap around. */
		if (index >= num_orders) index = 0;

		const Order *order = v->GetOrder(index);
		assert(order != nullptr);

		switch (order->GetType()) {
			case OT_GOTO_DEPOT:
				if (order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service) && !v->NeedsServicing()) {
					break;
				} else {
					return index;
				}

			case OT_SLOT:
				if (TraceRestrictSlot::IsValidID(order->GetDestination().base())) {
					switch (order->GetSlotSubType()) {
						case OSST_RELEASE:
							_pco_deferred_slot_membership.Initialise(v);
							_pco_deferred_slot_membership.RemoveSlot(order->GetDestination().ToSlotID());
							break;
						case OSST_TRY_ACQUIRE:
							ExecuteVehicleInSlotOrderCondition(v, TraceRestrictSlot::Get(order->GetDestination().base()), PCO_DEFERRED, true);
							break;
					}
				}
				break;

			case OT_SLOT_GROUP:
				switch (order->GetSlotGroupSubType()) {
					case OSGST_RELEASE: {
						const TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(order->GetDestination().base());
						if (sg != nullptr) {
							_pco_deferred_slot_membership.Initialise(v);
							bool check_owner = (sg->owner != v->owner);
							for (TraceRestrictSlotID slot_id : sg->contained_slots) {
								if (check_owner && !TraceRestrictSlot::Get(slot_id)->flags.Test(TraceRestrictSlot::Flag::Public)) {
									continue;
								}
								_pco_deferred_slot_membership.RemoveSlot(slot_id);
							}
						}
						break;
					}
				}
				break;

			case OT_COUNTER: {
				const TraceRestrictCounter *ctr = TraceRestrictCounter::GetIfValid(order->GetDestination().base());
				if (ctr != nullptr) {
					auto result = _pco_deferred_counter_values.insert(std::make_pair(ctr->index, ctr->value));
					result.first->second = TraceRestrictCounter::ApplyValue(result.first->second, static_cast<TraceRestrictCounterCondOpField>(order->GetCounterOperation()), order->GetXData());
				}
				break;
			}

			case OT_CONDITIONAL: {
				VehicleOrderID next = ProcessConditionalOrder(order, v, PCO_DEFERRED);
				if (next != INVALID_VEH_ORDER_ID) {
					depth++;
					index = next;
					/* Don't increment next, so no break here. */
					continue;
				}
				break;
			}

			case OT_DUMMY:
			case OT_LABEL:
				break;

			default:
				return index;
		}
		/* Don't increment inside the while because otherwise conditional
		 * orders can lead to an infinite loop. */
		++index;
		depth++;
	} while (depth < max_depth);

	/* Wrap around. */
	if (index >= num_orders) index = 0;

	return index;
}

void FlushAdvanceOrderIndexDeferred(const Vehicle *v, bool apply)
{
	if (apply) {
		_pco_deferred_slot_membership.ApplyToVehicle();
		for (auto item : _pco_deferred_counter_values) {
			TraceRestrictCounter::Get(item.first)->UpdateValue(item.second);
		}
	} else {
		for (auto item : _pco_deferred_original_percent_cond) {
			item.first->SetJumpCounter(item.second);
		}
	}

	_pco_deferred_slot_membership.Clear();
	_pco_deferred_counter_values.clear();
	_pco_deferred_original_percent_cond.clear();
}

/**
 * R3R (KI-446): travel destination of an OT_GOTO_COUPLE order.
 *
 * UpdateOrderDest() resolved a plain station destination to Station::xy, the
 * anchor tile of the station. On a station with more than one platform that
 * anchor is unrelated to the platform the paired consist stands on, so PBS
 * drove the locomotive into another platform than the one the couple
 * pathfinder had reserved. Aim at the tile of the paired consist instead: that
 * is the platform the couple pathfinder targets, so destination and path agree.
 *
 * R3R (第 345 轮): the tile no longer has to be a station tile. A consist that
 * waits on plain track or at a waypoint left the order without any destination
 * at all, which in turn starved the plain-pathfinder fallback of KI-511 (no
 * target tile -> no path). Any rail tile the consist stands on is a valid aim
 * point; the plain station anchor remains the fallback when no pair is known.
 *
 * R3R (第 346 轮, KI-515): aim at the *nearest* unit of the paired consist
 * instead of its chain head. The chain head tile is occupied by the consist
 * itself; a long consist (33 units in the field report) lies along the platform
 * for dozens of tiles, so a pathfinder told to reach the head tile can never
 * arrive there and detours onto the other track of the same station -- which
 * the player sees as the locomotive taking the wrong track. The unit closest to
 * the locomotive is both the nearest coupling end and a tile the locomotive can
 * actually stop at. The chain head tile stays as the last resort, word for word
 * as before. Restricting the result to the locomotive's own station was
 * deliberately left out (player decision of 2026-10-28, C-2).
 *
 * @param v The vehicle that is about to travel to its couple target.
 * @return Tile to travel to, or INVALID_TILE to keep the plain station anchor.
 */
static TileIndex R3RGetCoupleOrderDestination(const Vehicle *v)
{
	if (v->type != VehicleType::Train) return INVALID_TILE;

	const Train *const tgt = R3RGetCouplePairPartner(Train::From(v));
	if (tgt == nullptr) return INVALID_TILE;

	const int self_x = (int)TileX(v->tile);
	const int self_y = (int)TileY(v->tile);

	TileIndex best_tile = INVALID_TILE;
	int best_dist = -1;

	for (const Vehicle *u = tgt; u != nullptr; u = u->Next()) {
		const TileIndex t = u->tile;
		if (!IsValidTile(t)) continue;

		switch (GetTileType(t)) {
			case TileType::Railway:
			case TileType::Station:
			case TileType::TunnelBridge:
				break;

			default:
				continue;
		}

		const int dx = (int)TileX(t) - self_x;
		const int dy = (int)TileY(t) - self_y;
		const int adx = dx < 0 ? -dx : dx;
		const int ady = dy < 0 ? -dy : dy;
		const int dist = adx > ady ? adx : ady;

		if (best_dist < 0 || dist < best_dist) {
			best_dist = dist;
			best_tile = t;
		}
	}

	if (best_tile != INVALID_TILE) return best_tile;

	/* No unit of the pair yielded a usable tile: keep the pre-346 behaviour. */
	const TileIndex target_tile = tgt->tile;
	if (!IsValidTile(target_tile)) return INVALID_TILE;

	switch (GetTileType(target_tile)) {
		case TileType::Railway:
		case TileType::Station:
		case TileType::TunnelBridge:
			break;

		default:
			return INVALID_TILE;
	}

	return target_tile;
}

/**
 * Update the vehicle's destination tile from an order.
 * @param order the order the vehicle currently has
 * @param v the vehicle to update
 * @param conditional_depth the depth (amount of steps) to go with conditional orders. This to prevent infinite loops.
 * @param pbs_look_ahead Whether we are forecasting orders for pbs reservations in advance. If true, the order indices must not be modified.
 * @return \c true iff the order is suitable for reversing.
 */
bool UpdateOrderDest(Vehicle *v, const Order *order, int conditional_depth, bool pbs_look_ahead)
{
	if (conditional_depth > std::min<int>(64, v->GetNumOrders())) {
		v->current_order.Free();
		v->SetDestTile(INVALID_TILE);
		return false;
	}

	switch (order->GetType()) {
		case OT_GOTO_STATION:
			v->SetDestTile(v->GetOrderStationLocation(order->GetDestination().ToStationID()));
			return true;

		case OT_GOTO_DEPOT:
			if (order->GetDepotOrderType().Test(OrderDepotTypeFlag::Service) && !v->NeedsServicing()) {
				assert(!pbs_look_ahead);
				UpdateVehicleTimetable(v, true);
				v->IncrementRealOrderIndex();
				break;
			}

			if (v->current_order.GetDepotActionType() & ODATFB_NEAREST_DEPOT) {
				/* If the vehicle can't find its destination, delay its next search.
				 * In case many vehicles are in this state, use the vehicle index to spread out pathfinder calls. */
				if (v->dest_tile == INVALID_TILE && (_state_ticks.base() & 0x3F) != (v->index.base() & 0x3F)) break;

				/* We need to search for the nearest depot (hangar). */
				ClosestDepot closest_depot = v->FindClosestDepot();

				if (closest_depot.found) {
					/* PBS reservations cannot reverse */
					if (pbs_look_ahead && closest_depot.reverse) return false;

					v->SetDestTile(closest_depot.location);
					v->current_order.SetDestination(closest_depot.destination);

					/* If there is no depot in front, reverse automatically (trains only) */
					if (v->type == VehicleType::Train && closest_depot.reverse) Command<Commands::ReverseTrainDirection>::Do(DoCommandFlag::Execute, v->index, false);

					if (v->type == VehicleType::Aircraft) {
						Aircraft *a = Aircraft::From(v);
						if (a->state == FLYING && a->targetairport != closest_depot.destination) {
							/* The aircraft is now heading for a different hangar than the next in the orders */
							AircraftNextAirportPos_and_Order(a);
						}
					}
					return true;
				}

				/* If there is no depot, we cannot help PBS either. */
				if (pbs_look_ahead) return false;

				UpdateVehicleTimetable(v, true);
				v->IncrementRealOrderIndex();
			} else {
				if (v->type != VehicleType::Aircraft) {
					v->SetDestTile(Depot::Get(order->GetDestination().ToStationID())->xy);
				} else {
					Aircraft *a = Aircraft::From(v);
					DestinationID destination = a->current_order.GetDestination();
					if (a->targetairport != destination) {
						/* The aircraft is now heading for a different hangar than the next in the orders */
						a->SetDestTile(a->GetOrderStationLocation(destination.ToStationID()));
					}
				}
				return true;
			}
			break;

		case OT_GOTO_COUPLE:
			if (order->GetCoupleIsDepot()) {
				DepotID depot_id = order->GetDestination().ToDepotID();
				if (!Depot::IsValidID(depot_id)) return false;
				v->SetDestTile(Depot::Get(depot_id)->xy);
			} else {
				/* R3R (KI-446): keep the travel target on the platform of the paired consist,
				 * so that the PBS destination and the couple pathfinder agree.
				 * R3R (第 345 轮): the pair wins over the station anchor unconditionally;
				 * the anchor is only the fallback while no pair is resolved. */
				const TileIndex couple_dest = R3RGetCoupleOrderDestination(v);
				const TileIndex station_dest = v->GetOrderStationLocation(order->GetDestination().ToStationID());
				v->SetDestTile(couple_dest != INVALID_TILE ? couple_dest : station_dest);
			}
			return true;

		case OT_GOTO_WAYPOINT:
			v->SetDestTile(Waypoint::Get(order->GetDestination().ToStationID())->xy);
			return true;

		case OT_CONDITIONAL: {
			assert(!pbs_look_ahead);
			VehicleOrderID next_order = ProcessConditionalOrder(order, v);
			if (next_order != INVALID_VEH_ORDER_ID) {
				/* Jump to next_order. cur_implicit_order_index becomes exactly that order,
				 * cur_real_order_index might come after next_order. */
				UpdateVehicleTimetable(v, false);
				v->cur_implicit_order_index = v->cur_real_order_index = next_order;
				v->UpdateRealOrderIndex();
				v->cur_timetable_order_index = v->GetIndexOfOrder(order);

				/* Disable creation of implicit orders.
				 * When inserting them we do not know that we would have to make the conditional orders point to them. */
				if (v->IsGroundVehicle()) {
					v->GetGroundVehicleFlags().Set(GroundVehicleFlag::SuppressImplicitOrders);
				}
			} else {
				v->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
				UpdateVehicleTimetable(v, true);
				v->IncrementRealOrderIndex();
			}
			break;
		}

		case OT_SLOT:
			assert(!pbs_look_ahead);
			if (order->GetDestination().base() != INVALID_TRACE_RESTRICT_SLOT_ID) {
				TraceRestrictSlot *slot = TraceRestrictSlot::GetIfValid(order->GetDestination().base());
				if (slot != nullptr) {
					switch (order->GetSlotSubType()) {
						case OSST_RELEASE:
							slot->Vacate(v);
							break;
						case OSST_TRY_ACQUIRE:
							slot->Occupy(v);
							break;
					}
				}
			}
			UpdateVehicleTimetable(v, true);
			v->IncrementRealOrderIndex();
			break;

		case OT_SLOT_GROUP:
			assert(!pbs_look_ahead);
			if (order->GetDestination().base() != INVALID_TRACE_RESTRICT_SLOT_GROUP) {
				TraceRestrictSlotGroup *sg = TraceRestrictSlotGroup::GetIfValid(order->GetDestination().base());
				if (sg != nullptr) {
					switch (order->GetSlotGroupSubType()) {
						case OSGST_RELEASE:
							TraceRestrictVacateSlotGroup(sg, v->owner, v);
							break;
					}
				}
			}
			UpdateVehicleTimetable(v, true);
			v->IncrementRealOrderIndex();
			break;

		case OT_COUNTER:
			assert(!pbs_look_ahead);
			if (order->GetDestination().base() != INVALID_TRACE_RESTRICT_COUNTER_ID) {
				TraceRestrictCounter *ctr = TraceRestrictCounter::GetIfValid(order->GetDestination().base());
				if (ctr != nullptr) {
					ctr->ApplyUpdate(static_cast<TraceRestrictCounterCondOpField>(order->GetCounterOperation()), order->GetXData());
				}
			}
			UpdateVehicleTimetable(v, true);
			v->IncrementRealOrderIndex();
			break;

		case OT_DUMMY:
		case OT_LABEL:
			assert(!pbs_look_ahead);
			UpdateVehicleTimetable(v, true);
			v->IncrementRealOrderIndex();
			break;

		default:
			v->SetDestTile(INVALID_TILE);
			return false;
	}

	assert(v->cur_implicit_order_index < v->GetNumOrders());
	assert(v->cur_real_order_index < v->GetNumOrders());

	/* Get the current order */
	order = v->GetOrder(v->cur_real_order_index);
	if (order != nullptr && order->IsType(OT_IMPLICIT)) {
		assert(v->GetNumManualOrders() == 0);
		order = nullptr;
	}

	if (order == nullptr) {
		v->current_order.Free();
		v->SetDestTile(INVALID_TILE);
		return false;
	}

	v->current_order = *order;
	return UpdateOrderDest(v, order, conditional_depth + 1, pbs_look_ahead);
}

/* R3R (KI-453, 第 286 轮): defined in train_cmd.cpp; used by ProcessOrders() below to
 * keep a "wait zone" waypoint order open until the train has really stopped on it. */
bool R3RTrainStopsAtWaypoint(const Train *v);

/**
 * Handle the orders of a vehicle and determine the next place
 * to go to if needed.
 * @param v the vehicle to do this for.
 * @return true *if* the vehicle is eligible for reversing
 *              (basically only when leaving a station).
 */
bool ProcessOrders(Vehicle *v)
{
	switch (v->current_order.GetType()) {
		case OT_GOTO_DEPOT:
			/* Let a depot order in the orderlist interrupt. */
			if (!v->current_order.GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) return false;
			break;

		case OT_LOADING:
			return false;

		case OT_LOADING_ADVANCE:
			return false;

		case OT_WAITING:
			return false;

		case OT_LEAVESTATION:
			if (v->type != VehicleType::Aircraft) return false;
			break;

		case OT_DECOUPLE:
		case OT_WAIT_COUPLE:
			/* Decouple orders are consumed by the station arrival logic; wait orders keep the vehicle waiting. */
			return false;

		case OT_GOTO_COUPLE:
			/* Coupling onto a consist is handled in the train movement code.
			 * R3R (reverted to station-entrance target): targeting the consist's
			 * own tile made the pathfinder "arrive" onto an occupied tile —
			 * the train never got a proper stop (overspeed message, no arrival
			 * handling) and never coupled. Target the station entrance instead:
			 * the train stops/creeps there and couples via movement collision. */
			UpdateOrderDest(v, &v->current_order);
			/* DEBUG (R3R — remove): log every GOTO_COUPLE ProcessOrders pass. */
			
			return false;

		default: break;
	}

	/**
	 * Reversing because of order change is allowed only just after leaving a
	 * station (and the difficulty setting to allowed, of course)
	 * this can be detected because only after OT_LEAVESTATION, current_order
	 * will be reset to nothing. (That also happens if no order, but in that case
	 * it won't hit the point in code where may_reverse is checked)
	 */
	bool may_reverse = v->current_order.IsType(OT_NOTHING);
	Vehicle *moving_front = v->GetMovingFront();

	v->vehicle_flags.Reset(VehicleFlag::ConditionalOrderWait);

	/* Check if we've reached a 'via' destination. */
	/* R3R (KI-453, 第 286 轮, 玩家拍板 F-285-2 折中)：等待区路点（当前路点订单的
	 * 下一条是 OT_GOTO_COUPLE，见 R3RTrainStopsAtWaypoint()）的完成判据从
	 * 「运动前端进路点格」改到「已经停在格末的停车标上」。
	 *
	 * 原生判据在车头刚进格那一 tick 就成立，于是 OT_GOTO_WAYPOINT 立刻被推到
	 * OT_GOTO_COUPLE：R3RTrainStopsAtWaypoint() 当场变假 ⇒ look-ahead 里
	 * 「在路点格末以 0 速停住」这个唯一目标消失 ⇒ 列车在路点格内重新加速
	 * （第 285 轮现场 55 → 19 → 30 → 最后被 MarkTrainAsStuck 的 ctx=stop-train
	 * 硬刹）。
	 *
	 * 这里只对这类路点追加「cur_speed == 0」一个条件：普通通过式路点、
	 * 以及带时间表等待的路点（本来就不进这个 via 分支）逐字不变。停稳之后
	 * 走的是同一段原生代码（last_station_visited / 时间表 / 隐式订单索引都照旧
	 * 处理），因此不需要另写一套订单推进逻辑。 */
	const bool r3r_wait_waypoint = v->type == VehicleType::Train && R3RTrainStopsAtWaypoint(static_cast<const Train *>(v));
	if (((v->current_order.IsType(OT_GOTO_STATION) && (v->current_order.GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION)) ||
			(v->current_order.IsType(OT_GOTO_WAYPOINT) && (!v->current_order.IsWaitTimetabled() || v->type != VehicleType::Train) &&
					!(r3r_wait_waypoint && v->cur_speed != 0))) &&
			IsTileType(moving_front->tile, TileType::Station) &&
			v->current_order.GetDestination() == GetStationIndex(moving_front->tile)) {
		v->DeleteUnreachedImplicitOrders();
		/* We set the last visited station here because we do not want
		 * the train to stop at this 'via' station if the next order
		 * is a no-non-stop order; in that case not setting the last
		 * visited station will cause the vehicle to still stop. */
		v->last_station_visited = v->current_order.GetDestination().ToStationID();
		UpdateVehicleTimetable(v, true);
		v->IncrementImplicitOrderIndex();
	}

	/* Get the current order */
	assert(v->cur_implicit_order_index == 0 || v->cur_implicit_order_index < v->GetNumOrders());
	v->UpdateRealOrderIndex();

	const Order *order = v->GetOrder(v->cur_real_order_index);
	if (order != nullptr && order->IsType(OT_IMPLICIT)) {
		assert(v->GetNumManualOrders() == 0);
		order = nullptr;
	}

	/* If no order, do nothing. */
	if (order == nullptr || (v->type == VehicleType::Aircraft && !CheckForValidOrders(v))) {
		if (v->type == VehicleType::Aircraft) {
			/* Aircraft do something vastly different here, so handle separately */
			HandleMissingAircraftOrders(Aircraft::From(v));
			return false;
		}

		v->current_order.Free();
		v->SetDestTile(INVALID_TILE);
		return false;
	}

	/* If it is unchanged, keep it. */
	if (order->Equals(v->current_order) && (v->type == VehicleType::Aircraft || v->dest_tile != INVALID_TILE) &&
			(v->type != VehicleType::Ship || !order->IsType(OT_GOTO_STATION) || Station::Get(order->GetDestination().ToStationID())->facilities.Test(StationFacility::Dock))) {
		return false;
	}

	/* Otherwise set it, and determine the destination tile. */
	v->current_order = *order;

	InvalidateVehicleOrder(v, VIWD_MODIFY_ORDERS);
	switch (v->type) {
		default:
			NOT_REACHED();

		case VehicleType::Road:
		case VehicleType::Train:
			break;

		case VehicleType::Aircraft:
		case VehicleType::Ship:
			DirtyVehicleListWindowForVehicle(v);
			break;
	}

	return UpdateOrderDest(v, order) && may_reverse;
}

bool Order::UseOccupancyValueForAverage() const
{
	if (this->GetOccupancy() == 0) return false;
	if (this->GetOccupancy() > 1) return true;

	if (this->IsType(OT_GOTO_STATION)) {
		OrderUnloadType unload_type = this->GetUnloadType();
		if ((unload_type == OrderUnloadType::Transfer || unload_type == OrderUnloadType::Unload) && this->GetLoadType() == OrderLoadType::NoLoad) return false;
	}

	return true;
}

/**
 * Check whether the given vehicle should stop at the given station
 * based on this order and the non-stop settings.
 * @param last_station_visited the last visited station.
 * @param station the station to stop at.
 * @param waypoint if station is a waypoint.
 * @return true if the vehicle should stop.
 */
bool Order::ShouldStopAtStation(StationID last_station_visited, StationID station, bool waypoint) const
{
	if (waypoint) return this->IsType(OT_GOTO_WAYPOINT) && this->IsWaitTimetabled() && this->dest == station;
	if (this->IsType(OT_LOADING_ADVANCE) && this->dest == station) return true;
	bool is_dest_station = this->IsType(OT_GOTO_STATION) && this->dest == station;

	return (!this->IsType(OT_GOTO_DEPOT) || this->GetDepotOrderType().Test(OrderDepotTypeFlag::PartOfOrders)) &&
			(last_station_visited != station) && // Do stop only when we've not just been there
			/* Finally do stop when there is no non-stop flag set for this type of station. */
			!(this->GetNonStopType() & (is_dest_station ? ONSF_NO_STOP_AT_DESTINATION_STATION : ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS));
}

/**
 * Check whether the given vehicle should stop at the given station
 * based on this order and the non-stop settings.
 * @param v       the vehicle that might be stopping.
 * @param station the station to stop at.
 * @param waypoint if station is a waypoint.
 * @return true if the vehicle should stop.
 */
/* R3R: defined in train_cmd.cpp. */
bool R3RTrainStopsAtWaypoint(const Train *v);
/* R3R (第 581 轮): defined in train_cmd.cpp; true when this station order is the
 * anchor of a "prepare the pairing early" window and the train still has no lock. */
bool R3RCouplePrepAtStationAnchor(const Train *v);

bool Order::ShouldStopAtStation(const Vehicle *v, StationID station, bool waypoint) const
{
	/* R3R: a train whose next order is a GOTO_COUPLE stops with its front at this waypoint.
	 * `this` must be the order being executed, so that only that train is affected; other
	 * trains using the same order still pass the waypoint as usual.
	 *
	 * R3R (KI-538, 第 373 轮续): the destination check is mandatory. Without it the
	 * "wait at the waypoint before coupling" rule fires at *every* waypoint tile the
	 * train happens to enter while the current order is the waypoint order, not only
	 * at the waypoint that order actually points at. In the reported case the train
	 * was parked on a different waypoint tile (42,13) after decoupling, the order
	 * aiming at (21,7) was treated as reached, MakeWaiting() kept that order's
	 * destination, and HandleWaiting() then advanced the index because a waypoint
	 * has no timetabled wait time -- the train never drove to (21,7) at all.
	 * The native branch below has the same `dest == station` requirement. */
	if (waypoint && v->type == VehicleType::Train && this == &v->current_order &&
			this->GetDestination().ToStationID() == station &&
			R3RTrainStopsAtWaypoint(static_cast<const Train *>(v))) return true;

	/* R3R (第 581 轮, C3/C4): 提前配对锚点所在的站台必须真的停车 —— 这就是"点 A"。
	 * 对"不停站"的车站命令尤其必要：不拦的话车头进站那一 tick 订单就被推进，
	 * 点 A 根本不存在，车会直接开过去。只有该订单确实是有效窗口的锚点时才生效，
	 * 普通不停站命令逐字不变。 */
	if (!waypoint && v->type == VehicleType::Train && this == &v->current_order &&
			this->GetDestination().ToStationID() == station &&
			R3RCouplePrepAtStationAnchor(static_cast<const Train *>(v))) return true;

	return this->ShouldStopAtStation(v->last_station_visited, station, waypoint);
}

/**
 * A vehicle can leave the current station with cargo if:
 * 1. it can load cargo here OR
 * 2a. it could leave the last station with cargo AND
 * 2b. it doesn't have to unload all cargo here.
 * @param has_cargo Whether the vehicle has cargo.
 * @return \c true iff the vehicle can leave.
 */
bool Order::CanLeaveWithCargo(bool has_cargo, CargoType cargo) const
{
	if (this->GetCargoLoadType(cargo) != OrderLoadType::NoLoad) return true;

	if (has_cargo) {
		const OrderUnloadType unload_type = this->GetCargoUnloadType(cargo);
		return !(unload_type == OrderUnloadType::Unload || unload_type == OrderUnloadType::Transfer);
	} else {
		return false;
	}
}

/**
 * Mass change the target of an order.
 * This implemented by adding a new order and if that succeeds deleting the previous one.
 * @param flags operation to perform
 * @param from_dest The destination ID to change from
 * @param vehtype The vehicle type
 * @param order_type The order type
 * @param cargo_filter Cargo filter
 * @param to_dest The destination ID to change to
 * @return the cost of this operation or an error
 */
CommandCost CmdMassChangeOrder(DoCommandFlags flags, DestinationID from_dest, VehicleType vehtype, OrderType order_type, CargoType cargo_filter, DestinationID to_dest)
{
	if (flags.Test(DoCommandFlag::Execute)) {
		for (Vehicle *v : Vehicle::IterateTypeFrontOnly(vehtype)) {
			if (v->IsPrimaryVehicle() && R3RCheckScheduleEditOwnership(v).Succeeded() && VehicleCargoFilter(v, cargo_filter)) {
				uint index = 0;
				for (const Order *order : v->Orders()) {
					if (order->GetDestination() == from_dest && order->IsType(order_type) &&
							!(order_type == OT_GOTO_DEPOT && order->GetDepotActionType() & ODATFB_NEAREST_DEPOT)) {
						Order new_order(*order);
						new_order.SetDestination(to_dest);
						if (CmdInsertOrderIntl(flags, v, index + 1, new_order, {CmdInsertOrderIntlFlag::AllowLoadByCargoType, CmdInsertOrderIntlFlag::AllowDuplicateUnbunch}).Succeeded()) {
							Command<Commands::DeleteOrder>::Do(flags, v->index, index);
						}
					}
					index++;
				}
			}
		}
	}
	return CommandCost();
}

void UpdateOrderUIOnDateChange()
{
	SetWindowClassesDirty(WindowClass::VehicleOrders);
	SetWindowClassesDirty(WindowClass::VehicleTimetable);
	SetWindowClassesDirty(WindowClass::ScheduledDispatchSlots);
	InvalidateWindowClassesData(WindowClass::DepartureBoard);
}

const char *GetOrderTypeName(OrderType order_type)
{
	static const char *names[] = {
		"OT_NOTHING",
		"OT_GOTO_STATION",
		"OT_GOTO_DEPOT",
		"OT_LOADING",
		"OT_LEAVESTATION",
		"OT_DUMMY",
		"OT_GOTO_WAYPOINT",
		"OT_CONDITIONAL",
		"OT_IMPLICIT",
		"OT_WAITING",
		"OT_LOADING_ADVANCE",
		"OT_SLOT",
		"OT_COUNTER",
		"OT_LABEL",
		"OT_SLOT_GROUP",
		"OT_DECOUPLE",
		"OT_GOTO_COUPLE",
		"OT_WAIT_COUPLE",
		"OT_COUPLE_END",
	};
	static_assert(lengthof(names) == OT_END);
	if (order_type < OT_END) return names[order_type];
	return "???";
}

void InsertOrderCmdData::SerialisePayload(BufferSerialisationRef buffer) const
{
	buffer.Send_generic(this->veh);
	buffer.Send_generic(this->sel_ord);
	buffer.Send_generic(this->new_order);
}

bool InsertOrderCmdData::Deserialise(DeserialisationBuffer &buffer, StringValidationSettings default_string_validation)
{
	buffer.Recv_generic(this->veh, default_string_validation);
	buffer.Recv_generic(this->sel_ord, default_string_validation);
	buffer.Recv_generic(this->new_order, default_string_validation);

	return true;
}

void InsertOrderCmdData::FormatDebugSummary(format_target &output) const
{
	output.format("{}, {}, order: ", this->veh, this->sel_ord);

	auto handler = [&]<size_t... Tindices>(std::index_sequence<Tindices...>) {
		output.format(Order::CMD_TUPLE_FMT, std::get<Tindices>(this->new_order)...);
	};
	handler(std::make_index_sequence<std::tuple_size_v<decltype(this->new_order)>>{});
}

/* R3R (第 421 轮, C-8 / E-2): same wire format as InsertOrderCmdData, with the
 * VehicleID replaced by an OrderList index. */
void InsertLooseOrderCmdData::SerialisePayload(BufferSerialisationRef buffer) const
{
	buffer.Send_generic(this->order_list);
	buffer.Send_generic(this->sel_ord);
	buffer.Send_generic(this->new_order);
}

bool InsertLooseOrderCmdData::Deserialise(DeserialisationBuffer &buffer, StringValidationSettings default_string_validation)
{
	buffer.Recv_generic(this->order_list, default_string_validation);
	buffer.Recv_generic(this->sel_ord, default_string_validation);
	buffer.Recv_generic(this->new_order, default_string_validation);

	return true;
}

void InsertLooseOrderCmdData::FormatDebugSummary(format_target &output) const
{
	output.format("orderlist {}, {}, order: ", this->order_list, this->sel_ord);

	auto handler = [&]<size_t... Tindices>(std::index_sequence<Tindices...>) {
		output.format(Order::CMD_TUPLE_FMT, std::get<Tindices>(this->new_order)...);
	};
	handler(std::make_index_sequence<std::tuple_size_v<decltype(this->new_order)>>{});
}

void BulkOrderCmdData::SerialisePayload(BufferSerialisationRef buffer) const
{
	buffer.Send_generic(this->veh);
	buffer.Send_buffer(this->cmds);
}

bool BulkOrderCmdData::Deserialise(DeserialisationBuffer &buffer, StringValidationSettings default_string_validation)
{
	buffer.Recv_generic(this->veh, default_string_validation);
	this->cmds = buffer.Recv_buffer();
	if (this->cmds.size() > BULK_ORDER_MAX_CMD_SIZE) return false;
	return true;
}

void BulkOrderCmdData::FormatDebugSummary(format_target &output) const
{
	output.format("{}, {} command bytes", this->veh, this->cmds.size());
}

/**
 * Bulk order operation
 * @param flags Operation to perform.
 * @param cmd_data Command data.
 * @return the cost of this operation or an error
 */
CommandCost CmdBulkOrder(DoCommandFlags flags, const BulkOrderCmdData &cmd_data)
{
	Vehicle *v = Vehicle::GetIfValid(cmd_data.veh);
	if (v == nullptr || !IsCompanyBuildableVehicleType(v) || !v->IsPrimaryVehicle()) return CMD_ERROR;

	CommandCost ret = R3RCheckScheduleEditOwnership(v);
	if (ret.Failed()) return ret;

	/* R3R (KI-132): refuse to edit an order list which a cross-company coupling
	 * handed to this train -- see R3ROrdersSharedWithOtherCompany(). Without this
	 * check the owner of the chain head could modify (and later execute) the
	 * schedule that belongs to the other company's segment. */
	if (R3ROrdersSharedWithOtherCompany(v)) return CMD_ERROR;

	if (flags.Test(DoCommandFlag::Execute)) {
		InvalidateWindowData(WindowClass::VehicleOrderImportErrors, v->index);

		if (v->GetEffectiveOrders() == nullptr) {
			if (!OrderList::CanAllocateItem()) return CommandCost(STR_ERROR_NO_MORE_SPACE_FOR_ORDERS);
			v->orders = OrderList::Create(nullptr, v);
		}

		VehicleOrderID insert_pos = INVALID_VEH_ORDER_ID;
		VehicleOrderID modify_pos = INVALID_VEH_ORDER_ID;
		CommandCost last_result = CommandCost();

		uint active_schedule_id = UINT_MAX;
		DispatchSchedule *active_schedule = nullptr;
		uint32_t active_schedule_after_end = 0;
		bool update_active_schedule = false;

		bool dirty_dispatch_windows = false;

		auto flush_active_schedule = [&]() {
			if (update_active_schedule) {
				active_schedule->UpdateScheduledDispatch(nullptr);
				update_active_schedule = false;
				dirty_dispatch_windows = true;
			}
		};

		auto create_error_order = [&]() {
			Order error_order;
			error_order.MakeLabel(OLST_ERROR);
			error_order.SetColour(Colours::Red);
			error_order.SetLabelError(OrderLabelError::ParseError);

			if (modify_pos != INVALID_VEH_ORDER_ID) {
				DeleteOrder(v, modify_pos);
				InsertOrder(v, std::move(error_order), modify_pos);
				modify_pos = INVALID_VEH_ORDER_ID;
			} else {
				if (v->GetNumOrders() < MAX_VEH_ORDER_ID) InsertOrder(v, std::move(error_order), insert_pos);
			}
			last_result = CommandCost();
		};

		DeserialisationBuffer buf(cmd_data.cmds.data(), cmd_data.cmds.size());
		while (buf.CanDeserialiseBytes(1, false)) {
			const BulkOrderOp op = static_cast<BulkOrderOp>(buf.Recv_uint8());
			switch (op) {
				case BulkOrderOp::ClearOrders:
					ClearVehicleOrders(v);
					insert_pos = INVALID_VEH_ORDER_ID;
					modify_pos = INVALID_VEH_ORDER_ID;
					break;

				case BulkOrderOp::Insert: {
					Order new_order{};
					buf.Recv_generic_member_ptrs(new_order, Order::GetCmdRefFields());
					if (buf.error) return CMD_ERROR;
					last_result = CmdInsertOrderIntl(flags, v, insert_pos, new_order, {});
					auto result_pos = last_result.GetResultData<VehicleOrderID>();
					if (last_result.Succeeded() && result_pos.has_value()) {
						modify_pos = *result_pos;
						if (insert_pos != INVALID_VEH_ORDER_ID) insert_pos++;
					} else {
						modify_pos = INVALID_VEH_ORDER_ID;
					}
					break;
				}

				case BulkOrderOp::Modify: {
					ModifyOrderFlags mof;
					uint16_t data;
					CargoType cargo_id;
					std::string text;
					buf.Recv_generic_seq({}, mof, data, cargo_id, text);
					if (buf.error) return CMD_ERROR;
					if (modify_pos != INVALID_VEH_ORDER_ID) {
						last_result = CmdModifyOrder(flags, cmd_data.veh, modify_pos, mof, data, cargo_id, text);
					}
					break;
				}

				case BulkOrderOp::Refit: {
					CargoType cargo;
					buf.Recv_generic(cargo, {});
					if (buf.error) return CMD_ERROR;
					if (modify_pos != INVALID_VEH_ORDER_ID) {
						last_result = CmdOrderRefit(flags, cmd_data.veh, modify_pos, cargo);
					}
					break;
				}

				case BulkOrderOp::Timetable: {
					ModifyTimetableFlags mtf;
					uint32_t data;
					ModifyTimetableCtrlFlags ctrl_flags;
					buf.Recv_generic_seq({}, mtf, data, ctrl_flags);
					if (buf.error) return CMD_ERROR;
					if (modify_pos != INVALID_VEH_ORDER_ID) {
						last_result = CmdChangeTimetable(flags, cmd_data.veh, modify_pos, mtf, data, ctrl_flags);
					}
					break;
				}

				case BulkOrderOp::InsertFail:
					modify_pos = INVALID_VEH_ORDER_ID;
					create_error_order();
					break;

				case BulkOrderOp::ReplaceWithFail:
					if (modify_pos != INVALID_VEH_ORDER_ID) {
						create_error_order();
					}
					break;

				case BulkOrderOp::ReplaceOnFail:
					if (last_result.Failed()) {
						create_error_order();
					}
					break;

				case BulkOrderOp::SeekTo:
					buf.Recv_generic_integer(insert_pos);
					modify_pos = insert_pos;
					if (insert_pos > v->GetNumOrders()) insert_pos = INVALID_VEH_ORDER_ID;
					if (modify_pos >= v->GetNumOrders()) modify_pos = INVALID_VEH_ORDER_ID;
					last_result = CommandCost();
					break;

				case BulkOrderOp::Move: {
					VehicleOrderID from;
					VehicleOrderID to;
					uint16_t count;
					buf.Recv_generic_seq({}, from, to, count);
					if (buf.error) return CMD_ERROR;
					if (count == INVALID_VEH_ORDER_ID) count = v->GetNumOrders() - from;
					last_result = CmdMoveOrder(flags, cmd_data.veh, from, to, count);
					insert_pos = INVALID_VEH_ORDER_ID;
					modify_pos = INVALID_VEH_ORDER_ID;
					break;
				}

				case BulkOrderOp::AdjustTravelAfterReverse: {
					VehicleOrderID start;
					uint16_t count;
					buf.Recv_generic_seq({}, start, count);
					if (buf.error) return CMD_ERROR;
					if (count == INVALID_VEH_ORDER_ID) count = v->GetNumOrders() - start;
					if (start < v->GetNumOrders() && start + count <= v->GetNumOrders() && v->GetNumOrders() > 1) {
						std::vector<Order> &orders = v->GetEffectiveOrders()->GetOrderVector();
						AdjustTravelAfterOrderReverse(std::span<Order>(orders).subspan(start, count));
						for (Vehicle *u = v->FirstShared(); u != nullptr; u = u->NextShared()) {
							InvalidateVehicleOrder(u, VIWD_MODIFY_ORDERS);
						}
					}
					insert_pos = INVALID_VEH_ORDER_ID;
					modify_pos = INVALID_VEH_ORDER_ID;
					break;
				}

				case BulkOrderOp::SetRouteOverlayColour: {
					Colours colour;
					buf.Recv_generic_integer(colour);
					if (buf.error) return CMD_ERROR;
					CmdSetRouteOverlayColour(flags, cmd_data.veh, colour);
					break;
				}

				/* Scheduled dispatch opcodes follow */

				case BulkOrderOp::ClearSchedules:
					for (Vehicle *u = v->FirstShared(); u != nullptr; u = u->NextShared()) {
						u->dispatch_records.clear();
					}
					if (v->GetNumOrders() == 0) {
						/* No orders, fast path */
						v->GetEffectiveOrders()->GetScheduledDispatchScheduleSet().clear();
						SchdispatchInvalidateWindows(v);
					} else {
						/* Delete schedules individually, perform order updates */
						for (uint i = v->GetEffectiveOrders()->GetScheduledDispatchScheduleCount(); i > 0; i--) {
							CmdSchDispatchRemoveSchedule(flags, cmd_data.veh, i - 1);
						}
					}
					break;

				case BulkOrderOp::AppendSchedule: {
					flush_active_schedule();

					StateTicks start_tick;
					uint32_t duration;
					buf.Recv_generic_seq({}, start_tick, duration);
					if (buf.error) return CMD_ERROR;
					if (CmdSchDispatchAddNewSchedule(flags, cmd_data.veh, start_tick, duration).Succeeded()) {
						active_schedule_id = v->GetEffectiveOrders()->GetScheduledDispatchScheduleCount() - 1;
						active_schedule = &v->GetEffectiveOrders()->GetDispatchScheduleByIndex(active_schedule_id);
						active_schedule_after_end = 0;
					} else {
						active_schedule_id = UINT_MAX;
						active_schedule = nullptr;
					}
					break;
				}

				case BulkOrderOp::SelectSchedule: {
					flush_active_schedule();

					buf.Recv_generic_seq({}, active_schedule_id);
					if (buf.error) return CMD_ERROR;
					if (active_schedule_id >= v->GetEffectiveOrders()->GetScheduledDispatchScheduleCount()) {
						active_schedule_id = UINT_MAX;
						active_schedule = nullptr;
					} else {
						active_schedule = &v->GetEffectiveOrders()->GetDispatchScheduleByIndex(active_schedule_id);
						const std::vector<DispatchSlot> &dslist = active_schedule->GetScheduledDispatch();
						active_schedule_after_end = dslist.empty() ? 0 : dslist.back().offset + 1;
					}
					break;
				}

				case BulkOrderOp::SetDispatchEnabled: {
					bool enabled;
					buf.Recv_generic_seq({}, enabled);
					if (buf.error) return CMD_ERROR;
					CmdSchDispatchSetEnabled(flags, cmd_data.veh, enabled);
					break;
				}

				case BulkOrderOp::RenameSchedule: {
					std::string text;
					buf.Recv_generic_seq({}, text);
					if (buf.error) return CMD_ERROR;
					if (active_schedule_id != UINT_MAX) {
						CmdSchDispatchRenameSchedule(flags, cmd_data.veh, active_schedule_id, text);
					}
					break;
				}

				case BulkOrderOp::RenameScheduleTag: {
					uint16_t tag_id;
					std::string text;
					buf.Recv_generic_seq({}, tag_id, text);
					if (buf.error) return CMD_ERROR;
					if (active_schedule_id != UINT_MAX) {
						CmdSchDispatchRenameTag(flags, cmd_data.veh, active_schedule_id, tag_id, text);
					}
					break;
				}

				case BulkOrderOp::EditScheduleRoute: {
					DispatchSlotRouteID route_id;
					std::string text;
					buf.Recv_generic_seq({}, route_id, text);
					if (buf.error) return CMD_ERROR;
					if (active_schedule_id != UINT_MAX) {
						CmdSchDispatchEditRoute(flags, cmd_data.veh, active_schedule_id, route_id, text);
					}
					break;
				}

				case BulkOrderOp::SetScheduleMaxDelay: {
					uint32_t delay;
					buf.Recv_generic_seq({}, delay);
					if (buf.error) return CMD_ERROR;
					if (active_schedule_id != UINT_MAX) {
						active_schedule->SetScheduledDispatchDelay(delay);
						dirty_dispatch_windows = true;
					}
					break;
				}

				case BulkOrderOp::SetScheduleReuseSlots: {
					bool reuse;
					buf.Recv_generic_seq({}, reuse);
					if (buf.error) return CMD_ERROR;
					if (active_schedule_id != UINT_MAX) {
						active_schedule->SetScheduledDispatchReuseSlots(reuse);
						dirty_dispatch_windows = true;
					}
					break;
				}

				case BulkOrderOp::AddScheduleSlot:
				case BulkOrderOp::AddScheduleSlotWithFlags: {
					uint32_t offset;
					uint16_t flags = 0;
					DispatchSlotRouteID route_id = 0;
					buf.Recv_generic_seq({}, offset);
					if (op == BulkOrderOp::AddScheduleSlotWithFlags) buf.Recv_generic_seq({}, flags, route_id);
					if (buf.error) return CMD_ERROR;
					if (active_schedule_id != UINT_MAX) {
						std::vector<DispatchSlot> &dslist = active_schedule->GetScheduledDispatchMutable();
						if (offset >= active_schedule_after_end) {
							/* Append to end, fast path */
							dslist.push_back({ offset, flags, route_id });
							active_schedule_after_end = offset + 1;
						} else {
							auto insert_position = std::lower_bound(dslist.begin(), dslist.end(), DispatchSlot{ offset, 0 });
							if (insert_position != dslist.end() && insert_position->offset == offset) {
								insert_position->flags = flags;
								insert_position->route_id = route_id;
							} else {
								dslist.insert(insert_position, { offset, flags, route_id });
							}
						}
						update_active_schedule = true;
					}
					break;
				}

				default:
					return CMD_ERROR;
			}
		}

		flush_active_schedule();
		if (dirty_dispatch_windows) {
			SetTimetableWindowsDirty(v, STWDF_SCHEDULED_DISPATCH);
		}

		if (buf.error) return CMD_ERROR;
	}

	return CommandCost();
}
