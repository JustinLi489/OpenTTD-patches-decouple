/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file order_base.h Base class for orders. */

#ifndef ORDER_BASE_H
#define ORDER_BASE_H

#include "order_type.h"
#include "core/pool_type.hpp"
#include "core/bitmath_func.hpp"
#include "cargo_type.h"
#include "depot_type.h"
#include "direction_type.h"
#include "station_type.h"
#include "station_container.h"
#include "tile_type.h"
#include "vehicle_type.h"
#include "cargotype.h"
#include "company_type.h"
#include "couple_group_type.h"
#include "date_type.h"
#include "gfx_type.h"
#include "sl/saveload_common_type.h"

#include <memory>
#include <string>
#include <vector>
#include "3rdparty/cpp-btree/btree_map.h"

using OrderPool = Pool<OrderPoolItem, OrderID, 256>;
using OrderListPool = Pool<OrderList, OrderListID, 128>;
extern OrderPool _order_pool;
extern OrderListPool _orderlist_pool;
extern btree::btree_map<uint32_t, uint32_t> _order_destination_refcount_map;
extern bool _order_destination_refcount_map_valid;

static const StationID ORDER_NO_VIA_STATION{0xFFFE};

inline uint32_t OrderDestinationRefcountMapKey(DestinationID dest, CompanyID cid, OrderType order_type, VehicleType veh_type)
{
	static_assert(sizeof(dest) == 2);
	static_assert(OT_END <= 32);
	/* Bit layout: dest (16) | cid (8) | order_type (5) | veh_type (3). */
	return (((uint32_t) dest.base()) << 20) | (((uint32_t) cid.base()) << 12) | (((uint32_t) order_type) << 7) | ((uint32_t) veh_type);
}

template <typename F> void IterateOrderRefcountMapForDestinationID(DestinationID dest, F handler)
{
	for (auto lb = _order_destination_refcount_map.lower_bound(OrderDestinationRefcountMapKey(dest, (CompanyID) 0, (OrderType) 0, (VehicleType) 0)); lb != _order_destination_refcount_map.end(); ++lb) {
		if (GB(lb->first, 16, 16) != dest) return;
		if (lb->second && !handler((CompanyID) GB(lb->first, 8, 8), (OrderType) GB(lb->first, 4, 4), (VehicleType) GB(lb->first, 0, 4), lb->second)) return;
	}
}

void IntialiseOrderDestinationRefcountMap();
void ClearOrderDestinationRefcountMap();

/*
 * xflags bits:
 * Bit 0:    OT_CONDITIONAL and OT_GOTO_DEPOT: IsWaitTimetabled(): Depot: wait is timetabled, conditional: branch travel time
 * Bit 1:    IsWaitFixed(): Wait time fixed
 * Bits 2-3: GetLeaveType(): Order leave type
 * Bit 4:    IsTravelFixed(): Travel time fixed
 * Bits 5-7: GetRoadVehTravelDirection(): Road vehicle travel direction
 * Bit 5:    R3R: HasR3RStationSeparation(): OT_GOTO_STATION of a *train* order list carries
 *           the "自动调节班次" marker. Bits 5-7 are only ever written as a group by
 *           SetRoadVehTravelDirection() (road vehicles) and read by road vehicle code, and
 *           order lists are never shared across vehicle types, so a train station order may
 *           reuse bit 5 without disturbing the road vehicle field.
 *           R3R (第 619 轮): OT_GOTO_COUPLE also uses bit 5 for "与被挂列车重连运行"
 *           (HasCoupleRecoupleRun): the active coupling order whose air range is auto-filled
 *           from the trip record. OT_GOTO_COUPLE only exists in train order lists.
 * Bit 6:    R3R: HasR3RWaitDispatch(): OT_GOTO_STATION of a *train* order list carries the
 *           "等待分配" marker (claim a schedule from the station dispatch pool on arrival).
 *           Same rationale as bit 5: bits 5-7 are a road-vehicle-only group and never shared
 *           with train order lists.
 * Bit 7:    R3R: HasR3RStopAtStation(): OT_GOTO_STATION of a *train* order list carries the
 *           "到达后停止" marker (stop at the station and wait for the player to start the
 *           train again; no loading/unloading, the schedule does not advance).
 *           Same rationale as bits 5-6. The three R3R markers are mutually exclusive, the
 *           order window presents them as one three-way dropdown.
 */
/*
 * xdata users:
 * OT_COUNTER: Counter operation value (not counter ID)
 * OrderConditionVariable::SlotOccupancy, OrderConditionVariable::VehicleInSlot: Trace restrict slot ID
 * OrderConditionVariable::VehicleInSlotGroup: Trace restrict slot group ID
 * OrderConditionVariable::CounterValue: Bits 0-15: Counter comparison value, Bits 16-31: Counter ID
 * OrderConditionVariable::Timetable: Timetable lateness/earliness
 * OrderConditionVariable::TimeDate: Time/date
 * OrderConditionVariable::CargoWaitingAmount: Bits 0-15: Cargo quantity comparison value, Bits 16-31: Via station ID + 2
 * OrderConditionVariable::CargoWaitingAmountPercentage: Bits 0-15: Cargo quantity comparison value, Bits 16-31: Via station ID + 2
 * OrderConditionVariable::CargoLoadPercentage: Cargo percentage comparison value
 * OrderConditionVariable::DispatchSlot: Bits 0-15: Dispatch schedule ID
 * OrderConditionVariable::Percent: Bits 0-7: Jump counter
 * OT_GOTO_COUPLE: Bits 0-15: Trace restrict slot ID, Bits 16-31: temporary couple group ID + 1 (0 = none)
 * OT_WAIT_COUPLE: Bits 16-31: temporary couple group ID + 1 (0 = none)
 */
/*
 * xdata2 users:
 * OrderConditionVariable::CargoWaiting: Bits 0-15: Station ID to test + 1
 * OrderConditionVariable::CargoAcceptance: Bits 0-15: Station ID to test + 1
 * OrderConditionVariable::FreePlatforms: Bits 0-15: Station ID to test + 1
 * OrderConditionVariable::CargoWaitingAmount: Bits 0-15: Station ID to test + 1
 * OrderConditionVariable::CargoWaitingAmountPercentage: Bits 0-15: Station ID to test + 1, Bit 16: Refit mode
 * OrderConditionVariable::DispatchSlot: OCDM_ROUTE_ID: Bits 0-15: Route ID
 */

struct OrderExtraInfo {
	uint8_t cargo_type_flags[NUM_CARGO] = {}; ///< Load/unload types for each cargo type.
	uint32_t xdata = 0;                       ///< Extra arbitrary data
	uint32_t xdata2 = 0;                      ///< Extra arbitrary data
	uint16_t dispatch_index = 0;              ///< Scheduled dispatch index + 1
	uint8_t xflags = 0;                       ///< Extra flags
	uint8_t colour = 0;                       ///< Order colour + 1
	uint8_t decouple_first_orders = 0;        ///< OrderDecoupleOrdersFlags for the first part after decoupling.
	uint8_t decouple_second_orders = 0;       ///< OrderDecoupleOrdersFlags for the second part after decoupling.
};

namespace upstream_sl {
	SaveLoadTable GetOrderDescription();
	SaveLoadTable GetOrderListDescription();
	template <typename T>
	class SlOrders;
	class SlVehicleCommon;
	class SlVehicleDisaster;
}

/* If you change this, keep in mind that it is saved in 3 places:
 * - Load_ORDR, all the global orders
 * - Vehicle -> current_order
 * - REF_ORDER
 */
struct Order {
private:
	friend NamedSaveLoadTable GetVehicleDescription(VehicleType vt);      ///< Saving and loading the current order of vehicles.
	friend void Load_VEHS();                                              ///< Loading of ancient vehicles.
	friend NamedSaveLoadTable GetOrderDescription();                      ///< Saving and loading of orders.
	friend struct OrderExtraDataStructHandler;                            ///< Saving and loading of orders.
	friend struct VehicleOrderExtraDataStructHandler;                     ///< Saving and loading of orders.
	friend upstream_sl::SaveLoadTable upstream_sl::GetOrderDescription(); ///< Saving and loading of orders.
	template <typename T>
	friend class upstream_sl::SlOrders;
	friend upstream_sl::SlVehicleCommon;
	friend upstream_sl::SlVehicleDisaster;
	friend void Load_ORDX();                                             ///< Saving and loading of orders.
	friend void Load_VEOX();                                             ///< Saving and loading of orders.

	std::unique_ptr<OrderExtraInfo> extra; ///< Extra order info

	uint16_t flags{};              ///< Load/unload types, depot order/action types.
	DestinationID dest{};          ///< The destination of the order.
	uint8_t type{};                ///< The type of order + non-stop flags
	CargoType refit_cargo{};       ///< Refit CargoType
	uint8_t occupancy{};           ///< Estimate of vehicle occupancy on departure, for the current order, 0 indicates invalid, 1 - 101 indicate 0 - 100%

	TimetableTicks wait_time{};    ///< How long in ticks to wait at the destination.
	TimetableTicks travel_time{};  ///< How long in ticks the journey to this destination should take.
	uint16_t max_speed{};          ///< How fast the vehicle may go on the way to the destination.

	void AllocExtraInfo();
	void DeAllocExtraInfo();

	inline void CheckExtraInfoAlloced()
	{
		if (!this->extra) this->AllocExtraInfo();
	}

	inline uint8_t GetXFlags() const
	{
		return this->extra != nullptr ? this->extra->xflags : 0;
	}

	inline uint8_t &GetXFlagsRef()
	{
		this->CheckExtraInfoAlloced();
		return this->extra->xflags;
	}

public:
	inline uint32_t GetXData() const
	{
		return this->extra != nullptr ? this->extra->xdata : 0;
	}

	inline uint16_t GetXDataLow() const
	{
		return (uint16_t)GB(this->GetXData(), 0, 16);
	}

	inline uint16_t GetXDataHigh() const
	{
		return (uint16_t)GB(this->GetXData(), 16, 16);
	}

	inline uint32_t &GetXDataRef()
	{
		this->CheckExtraInfoAlloced();
		return this->extra->xdata;
	}

	inline void SetXDataLow(uint16_t data)
	{
		SB(this->GetXDataRef(), 0, 16, data);
	}

	inline void SetXDataHigh(uint16_t data)
	{
		SB(this->GetXDataRef(), 16, 16, data);
	}

	inline uint32_t GetXData2() const
	{
		return this->extra != nullptr ? this->extra->xdata2 : 0;
	}

	inline uint16_t GetXData2Low() const
	{
		return (uint16_t)GB(this->GetXData2(), 0, 16);
	}

	inline uint16_t GetXData2High() const
	{
		return (uint16_t)GB(this->GetXData2(), 16, 16);
	}

	inline uint32_t &GetXData2Ref()
	{
		this->CheckExtraInfoAlloced();
		return this->extra->xdata2;
	}

	inline void SetXData2Low(uint16_t data)
	{
		SB(this->GetXData2Ref(), 0, 16, data);
	}

	inline void SetXData2High(uint16_t data)
	{
		SB(this->GetXData2Ref(), 16, 16, data);
	}

	inline uint16_t GetRawFlags() const
	{
		return this->flags;
	}

	Order() : flags(0), refit_cargo(CARGO_NO_REFIT), max_speed(UINT16_MAX) {}
	Order(uint8_t type, uint16_t flags, DestinationID dest) : flags(flags), dest(dest), type(type), refit_cargo(CARGO_NO_REFIT), occupancy(0), wait_time(0), travel_time(0), max_speed(UINT16_MAX) {}
	~Order() {}

	Order(const Order& other)
	{
		this->AssignOrder(other);
	}

	Order(Order&& other) = default;

	inline Order& operator=(Order const& other)
	{
		this->AssignOrder(other);
		return *this;
	}

	static constexpr auto GetCmdRefFields() { return std::make_tuple(&Order::type, &Order::flags, &Order::dest, &Order::refit_cargo); }
	static constexpr char CMD_TUPLE_FMT[] = "t: {:X}, f: {:X}, d: {}, rc: {:X}";

	/**
	 * Check whether this order is of the given type.
	 * @param type the type to check against.
	 * @return true if the order matches.
	 */
	inline bool IsType(OrderType type) const { return this->GetType() == type; }

	/**
	 * Check whether this order is either of OT_LOADING or OT_LOADING_ADVANCE.
	 * @return true if the order matches.
	 */
	inline bool IsAnyLoadingType() const { return this->GetType() == OT_LOADING || this->GetType() == OT_LOADING_ADVANCE; }

	/**
	 * Get the type of order of this order.
	 *
	 * R3R (KI-302): the upstream layout stores the order type in bits 0..3 and uses
	 * bits 4..7 as type-specific payload (stop location bits 4..5, non-stop bits
	 * 6..7, condition comparator bits 5..7). The R3R types #OT_DECOUPLE,
	 * #OT_GOTO_COUPLE and #OT_WAIT_COUPLE therefore use base 15 (#OT_DECOUPLE) in
	 * bits 0..3 plus a 2 bit sub-type in bits 4..5. This keeps bits 4..5 free for
	 * #OrderStopLocation on regular orders; the old 5 bit encoding made "middle"
	 * / "through" stop locations collide with #OT_WAIT_COUPLE.
	 * @return the order type.
	 */
	inline OrderType GetType() const
	{
		const uint8_t base = GB(this->type, 0, 4);
		if (base != static_cast<uint8_t>(OT_DECOUPLE)) return static_cast<OrderType>(base);
		return static_cast<OrderType>(base + GB(this->type, 4, 2));
	}

	/**
	 * Set the type of order of this order.
	 *
	 * R3R (KI-302): types below #OT_DECOUPLE keep the upstream 4 bit base and leave
	 * the payload bits 4..7 untouched (they are written by the type-specific
	 * setters such as #SetStopLocation). The R3R types are stored as base
	 * #OT_DECOUPLE plus a sub-type in bits 4..5 and clear the remaining payload
	 * bits, matching the byte the old full assignment used to write.
	 * @param type the order type to set.
	 */
	inline void SetType(OrderType type)
	{
		if (type < OT_DECOUPLE) {
			SB(this->type, 0, 4, static_cast<uint8_t>(type));
		} else {
			this->type = static_cast<uint8_t>(OT_DECOUPLE) |
					((static_cast<uint8_t>(type) - static_cast<uint8_t>(OT_DECOUPLE)) << 4);
		}
	}

	void InvalidateGuiOnRemove();
	void Free();

	void MakeGoToStation(StationID destination);
	void MakeGoToDepot(DestinationID destination, OrderDepotTypeFlags order, OrderNonStopFlags non_stop_type = ONSF_NO_STOP_AT_INTERMEDIATE_STATIONS, OrderDepotActionFlags action = ODATF_SERVICE_ONLY, CargoType cargo = CARGO_NO_REFIT);
	void MakeGoToWaypoint(StationID destination);
	void MakeLoading(bool ordered);
	void MakeLeaveStation();
	void MakeDummy();
	void MakeConditional(VehicleOrderID order);
	void MakeImplicit(StationID destination);
	void MakeWaiting();
	void MakeLoadingAdvance(StationID destination);
	void MakeReleaseSlot();
	void MakeTryAcquireSlot();
	void MakeReleaseSlotGroup();
	void MakeChangeCounter();
	void MakeLabel(OrderLabelSubType subtype);
	void MakeDecouple(OrderDecoupleFlags decouple, uint8_t num_decouple);
	void MakeGoToCouple(DestinationID dest, OrderCoupleLoadFlags load = ODC_ANY, CargoType cargo = CT_COUPLE_ANY_CARGO, bool depot_target = false);
	void MakeWaitCouple();
	void MakeCoupleEnd();

	/**
	 * R3R (KI-302): convert the order type of this order from the old 5 bit
	 * encoding (OT_GOTO_COUPLE = 0x10, OT_WAIT_COUPLE = 0x11) to the current
	 * encoding. Does nothing when @p old_encoding is false.
	 * @param old_encoding whether this order was read from a savegame which used
	 * the old 5 bit order type encoding.
	 */
	void R3RMigrateOldTypeEncoding(bool old_encoding);

	/**
	 * Is this a 'goto' order with a real destination?
	 * @return True if the type is either #OT_GOTO_WAYPOINT, #OT_GOTO_DEPOT or #OT_GOTO_STATION.
	 */
	inline bool IsGotoOrder() const
	{
		return this->IsType(OT_GOTO_WAYPOINT) || this->IsType(OT_GOTO_DEPOT) || this->IsType(OT_GOTO_STATION) || this->IsType(OT_GOTO_COUPLE);
	}

	/**
	 * Is this an order with a BaseStation destination?
	 * @return True if the type is either #OT_IMPLICIT, #OT_GOTO_STATION or #OT_GOTO_WAYPOINT.
	 */
	inline bool IsBaseStationOrder() const
	{
		return this->IsType(OT_IMPLICIT) || this->IsType(OT_GOTO_STATION) || this->IsType(OT_GOTO_WAYPOINT);
	}

	/**
	 * Gets the destination of this order.
	 * @pre IsType(OT_GOTO_WAYPOINT) || IsType(OT_GOTO_DEPOT) || IsType(OT_GOTO_STATION) || IsSlotCounterOrder() || IsType(OT_LABEL).
	 * @return the destination of the order.
	 */
	inline DestinationID GetDestination() const { return this->dest; }

	/**
	 * Sets the destination of this order.
	 * @param destination the new destination of the order.
	 * @pre IsType(OT_GOTO_WAYPOINT) || IsType(OT_GOTO_DEPOT) || IsType(OT_GOTO_STATION) || IsSlotCounterOrder() || IsType(OT_LABEL).
	 */
	inline void SetDestination(DestinationID destination) { this->dest = destination; }

	/**
	 * Is this order a refit order.
	 * @pre IsType(OT_GOTO_DEPOT) || IsType(OT_GOTO_STATION)
	 * @return true if a refit should happen.
	 */
	inline bool IsRefit() const { return this->refit_cargo < NUM_CARGO || this->refit_cargo == CARGO_AUTO_REFIT; }

	/**
	 * Is this order a auto-refit order.
	 * @pre IsType(OT_GOTO_DEPOT) || IsType(OT_GOTO_STATION)
	 * @return true if a auto-refit should happen.
	 */
	inline bool IsAutoRefit() const { return this->refit_cargo == CARGO_AUTO_REFIT; }

	/**
	 * Get the cargo to to refit to.
	 * @pre IsType(OT_GOTO_DEPOT) || IsType(OT_GOTO_STATION)
	 * @return the cargo type.
	 */
	inline CargoType GetRefitCargo() const { return this->refit_cargo; }

	void SetRefit(CargoType cargo);

	/**
	 * Update the jump_counter of this order.
	 * @param percent the jump chance in %.
	 * @param dry_run whether this is a dry-run, so do not execute side-effects
	 * @return whether to jump or not.
	 * @pre IsType(OT_CONDITIONAL) && this->GetConditionVariable() == OrderConditionVariable::Percent.
	 */
	bool UpdateJumpCounter(uint8_t percent, bool dry_run);

	/**
	 * Is this order a OrderLoadType::FullLoad or OrderLoadType::FullLoadAny?
	 * @return true iff the order is a full load or full load any order.
	 */
	inline bool IsFullLoadOrder() const
	{
		return IsFullLoadOrderLoadType(this->GetLoadType());
	}

	/**
	 * How must the consist be loaded?
	 * @return The way to load the vehicle.
	 */
	inline OrderLoadType GetLoadType() const
	{
		return static_cast<OrderLoadType>(GB(this->flags, 4, 3));
	}

	/**
	 * How must the consist be loaded for this type of cargo?
	 * @pre GetLoadType() == OrderLoadType::CargoTypeLoad
	 * @param cargo_id The cargo type index.
	 * @return The load type for this cargo.
	 */
	inline OrderLoadType GetCargoLoadTypeRaw(CargoType cargo_id) const
	{
		assert(cargo_id < NUM_CARGO);
		if (!this->extra) return OrderLoadType::LoadIfPossible;
		return static_cast<OrderLoadType>(GB(this->extra->cargo_type_flags[cargo_id], 4, 4));
	}

	/**
	 * How must the consist be loaded for this type of cargo?
	 * @param cargo_id The cargo type index.
	 * @return The load type for this cargo.
	 */
	inline OrderLoadType GetCargoLoadType(CargoType cargo_id) const
	{
		assert(cargo_id < NUM_CARGO);
		OrderLoadType olf = this->GetLoadType();
		if (olf == OrderLoadType::CargoTypeLoad) olf = this->GetCargoLoadTypeRaw(cargo_id);
		return olf;
	}

	/**
	 * How must the consist be unloaded?
	 * @return The way to unload the vehicle.
	 */
	inline OrderUnloadType GetUnloadType() const
	{
		return static_cast<OrderUnloadType>(GB(this->flags, 0, 3));
	}

	/**
	 * How must the consist be unloaded for this type of cargo?
	 * @pre GetUnloadType() == OrderUnloadType::CargoTypeUnload
	 * @param cargo_id The cargo type index.
	 * @return The unload type for this cargo.
	 */
	inline OrderUnloadType GetCargoUnloadTypeRaw(CargoType cargo_id) const
	{
		assert(cargo_id < NUM_CARGO);
		if (!this->extra) return OrderUnloadType::UnloadIfPossible;
		return static_cast<OrderUnloadType>(GB(this->extra->cargo_type_flags[cargo_id], 0, 4));
	}

	/**
	 * How must the consist be unloaded for this type of cargo?
	 * @param cargo_id The cargo type index.
	 * @return The unload type for this cargo.
	 */
	inline OrderUnloadType GetCargoUnloadType(CargoType cargo_id) const
	{
		assert(cargo_id < NUM_CARGO);
		OrderUnloadType ouf = this->GetUnloadType();
		if (ouf == OrderUnloadType::CargoTypeUnload) ouf = this->GetCargoUnloadTypeRaw(cargo_id);
		return ouf;
	}

	template <typename F> CargoTypes FilterLoadUnloadTypeCargoMask(F filter_func, CargoTypes cargo_mask = ALL_CARGOTYPES)
	{
		if ((this->GetLoadType() == OrderLoadType::CargoTypeLoad) || (this->GetUnloadType() == OrderUnloadType::CargoTypeUnload)) {
			CargoTypes output_mask = cargo_mask;
			for (CargoType cargo : cargo_mask) {
				if (!filter_func(this, cargo)) output_mask.Reset(cargo);
			}
			return output_mask;
		} else {
			return filter_func(this, cargo_mask.FindFirstBit()) ? cargo_mask : CargoTypes{};
		}
	}

	/**
	 * At which stations must we stop?
	 * @return Which stations to stop at.
	 */
	inline OrderNonStopFlags GetNonStopType() const { return (OrderNonStopFlags)GB(this->type, 6, 2); }
	/**
	 * Where must we stop at the platform?
	 * @return Where at the platform to stop.
	 */
	inline OrderStopLocation GetStopLocation() const { return static_cast<OrderStopLocation>(GB(this->type, 4, 2)); }
	/**
	 * What caused us going to the depot?
	 * @return The reason to go to the depot.
	 */
	inline OrderDepotTypeFlags GetDepotOrderType() const { return static_cast<OrderDepotTypeFlags>(GB(this->flags, 0, 3)); }
	/**
	 * What are we going to do when in the depot.
	 * @return What to do in the depot.
	 */
	inline OrderDepotActionFlags GetDepotActionType() const { return (OrderDepotActionFlags)GB(this->flags, 3, 4); }
	/** Extra depot flags. */
	inline OrderDepotExtraFlags GetDepotExtraFlags() const { return static_cast<OrderDepotExtraFlags>(GB(this->flags, 8, 8)); }
	/** What waypoint flags? */
	inline OrderWaypointFlags GetWaypointFlags() const { return static_cast<OrderWaypointFlags>(GB(this->flags, 0, 3)); }

	/**
	 * What variable do we have to compare?
	 * @return The variable of the comparison.
	 */
	inline OrderConditionVariable GetConditionVariable() const { return static_cast<OrderConditionVariable>(GB(this->dest.value, 11, 5)); }

	/**
	 * What is the comparator to use?
	 * @return The comparator for the comparison.
	 */
	inline OrderConditionComparator GetConditionComparator() const { return static_cast<OrderConditionComparator>(GB(this->type, 5, 3)); }

	/**
	 * Get the order to skip to.
	 * @return The sub-order to skip to.
	 */
	inline VehicleOrderID GetConditionSkipToOrder() const { return this->flags; }

	/**
	 * Get the value to base the skip on.
	 * @return The value to compare the variable against.
	 */
	inline uint16_t GetConditionValue() const { return GB(this->dest.value, 0, 11); }
	/** Get counter for the 'jump xx% of times' option */
	inline int8_t GetJumpCounter() const { return GB(this->GetXData(), 0, 8); }
	/** Get counter operation */
	inline uint8_t GetCounterOperation() const { return GB(this->flags, 0, 8); }
	/** Get condition station ID */
	inline StationID GetConditionStationID() const { return (StationID)(this->GetXData2Low() - 1); }
	/** Has condition via station ID */
	inline bool HasConditionViaStation() const { return this->GetXDataHigh() != 0; }
	/** Get condition via station ID */
	inline StationID GetConditionViaStationID() const { return (StationID)(this->GetXDataHigh() - 2); }
	/** Get condition dispatch scheduled ID */
	inline uint16_t GetConditionDispatchScheduleID() const { return this->GetXDataLow(); }

	/**
	 * Set how the consist must be loaded.
	 * @param load_type The new load type, i.e. whether to load.
	 */
	inline void SetLoadType(OrderLoadType load_type)
	{
		SB(this->flags, 4, 3, to_underlying(load_type));
	}

	/**
	 * Set how the consist must be loaded for this type of cargo.
	 * @pre GetLoadType() == OrderLoadType::CargoTypeLoad
	 * @param load_type The load type.
	 * @param cargo_id The cargo type index.
	 */
	inline void SetLoadType(OrderLoadType load_type, CargoType cargo_id)
	{
		assert(cargo_id < NUM_CARGO);
		this->CheckExtraInfoAlloced();
		SB(this->extra->cargo_type_flags[cargo_id], 4, 4, to_underlying(load_type));
	}

	/**
	 * Set how the consist must be unloaded.
	 * @param unload_type The new unload type, i.e. whether to unload.
	 */
	inline void SetUnloadType(OrderUnloadType unload_type)
	{
		SB(this->flags, 0, 3, to_underlying(unload_type));
	}

	/**
	 * Set how the consist must be unloaded for this type of cargo.
	 * @pre GetUnloadType() == OrderUnloadType::CargoTypeUnload
	 * @param unload_type The unload type.
	 * @param cargo_id The cargo type index.
	 */
	inline void SetUnloadType(OrderUnloadType unload_type, CargoType cargo_id)
	{
		assert(cargo_id < NUM_CARGO);
		this->CheckExtraInfoAlloced();
		SB(this->extra->cargo_type_flags[cargo_id], 0, 4, to_underlying(unload_type));
	}

	/**
	 * Set whether we must stop at stations or not.
	 * @param non_stop_type The new non stop type, i.e. where to stop.
	 */
	inline void SetNonStopType(OrderNonStopFlags non_stop_type) { SB(this->type, 6, 2, non_stop_type); }
	/**
	 * Set where we must stop at the platform.
	 * @param stop_location The location to stop at.
	 */
	inline void SetStopLocation(OrderStopLocation stop_location) { SB(this->type, 4, 2, to_underlying(stop_location)); }

	/**
	 * R3R: Get the destination yard (站场) of this station order.
	 * 0 = whole station (no yard), 1..n = index of the yard in the destination
	 * station's yard list (see Station::R3RYardTiles()).
	 *
	 * The yard ID is stored in the high 16 bits of xdata2. Those bits are free
	 * for OT_GOTO_STATION orders (only OT_CONDITIONAL orders use the low bits
	 * for the dispatch schedule / condition station ID and, historically, a
	 * write-only flag in the high bits). Low bit 0 historically held the R3R
	 * reverse-at-station flag, which has been removed; it is never read anymore.
	 *
	 * Savegames written before the N-yard refactor stored the yard in bits 1..2
	 * of the low half (0/1/2/3 = whole/A/B/shared); those values are read back
	 * here as a fallback so old saves keep working.
	 *
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline uint16_t GetR3RYard() const
	{
		const uint16_t cur = static_cast<uint16_t>(this->GetXData2High());
		if (cur != 0) return cur; // 0 == Station::R3R_YARD_NONE (no yard)
		/* Legacy (SYRD v1) encoding: bits 1..2 of the low half. */
		return static_cast<uint16_t>(GB(this->GetXData2Low(), 1, 2));
	}

	/**
	 * R3R: Set the destination yard (站场) of this station order.
	 * @param yard 0 = whole station, 1..n = index of the yard in the
	 *             destination station's yard list.
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline void SetR3RYard(uint16_t yard)
	{
		/* Clear the legacy (SYRD v1) 2-bit field so GetR3RYard() does not fall
		 * back to it once a yard has been set through the new encoding. */
		SB(this->GetXData2Ref(), 1, 2, 0);
		this->SetXData2High(yard);
	}

	/**
	 * R3R: Does this station order carry the 「自动调节班次」(automatic separation) marker?
	 *
	 * The marker lives on the order, i.e. on the schedule, not on a vehicle: a vehicle
	 * whose effective order list contains at least one marked GOTO_STATION takes part in
	 * automatic separation (see UpdateVehicleTimetable in timetable_cmd.cpp). Marking one
	 * station order therefore switches 自动调节 on for *every* vehicle sharing that
	 * order list, exactly like the native vehicle-level VehicleFlag::TimetableSeparation
	 * applies to a whole timetable (R3RForEachTimetableVehicle).
	 *
	 * Storage: bit 5 of xflags (see the xflags comment at the top of this header).
	 * No savegame format change; xflags is already saved with the XSLFI_TIMETABLE_EXTRA
	 * extension.
	 *
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline bool HasR3RStationSeparation() const
	{
		return this->IsType(OT_GOTO_STATION) && HasBit(this->GetXFlags(), 5);
	}

	/**
	 * R3R: Set/clear the 「自动调节班次」marker of this station order.
	 * @param separation Whether the order carries the marker.
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline void SetR3RStationSeparation(bool separation)
	{
		if (HasBit(this->GetXFlags(), 5) == separation && this->extra != nullptr) return;
		AssignBit(this->GetXFlagsRef(), 5, separation);
	}

	/**
	 * R3R: Does this station order ask the station's dispatch pool for a schedule?
	 *
	 * Storage: bit 6 of xflags (see the xflags comment at the top of this header).
	 * No savegame format change; xflags is already saved with the XSLFI_TIMETABLE_EXTRA
	 * extension.
	 *
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline bool HasR3RWaitDispatch() const
	{
		return this->IsType(OT_GOTO_STATION) && HasBit(this->GetXFlags(), 6);
	}

	/**
	 * R3R: Set/clear the 「等待分配」marker of this station order.
	 * @param wait_dispatch Whether the order carries the marker.
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline void SetR3RWaitDispatch(bool wait_dispatch)
	{
		if (HasBit(this->GetXFlags(), 6) == wait_dispatch && this->extra != nullptr) return;
		AssignBit(this->GetXFlagsRef(), 6, wait_dispatch);
	}

	/**
	 * R3R: Does this station order stop the train and keep the schedule from advancing
	 * until the player starts the train again?
	 *
	 * Storage: bit 7 of xflags (see the xflags comment at the top of this header).
	 * No savegame format change; xflags is already saved with the XSLFI_TIMETABLE_EXTRA
	 * extension.
	 *
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline bool HasR3RStopAtStation() const
	{
		return this->IsType(OT_GOTO_STATION) && HasBit(this->GetXFlags(), 7);
	}

	/**
	 * R3R: Set/clear the 「到达后停止」marker of this station order.
	 * @param stop_at_station Whether the order carries the marker.
	 * @pre IsType(OT_GOTO_STATION).
	 */
	inline void SetR3RStopAtStation(bool stop_at_station)
	{
		if (HasBit(this->GetXFlags(), 7) == stop_at_station && this->extra != nullptr) return;
		AssignBit(this->GetXFlagsRef(), 7, stop_at_station);
	}

	/**
	 * Set the cause to go to the depot.
	 * @param depot_order_type The reason to go to the depot.
	 */
	inline void SetDepotOrderType(OrderDepotTypeFlags depot_order_type) { SB(this->flags, 0, 3, depot_order_type.base()); }
	/**
	 * Set what we are going to do in the depot.
	 * @param depot_service_type What to do in the depot.
	 */
	inline void SetDepotActionType(OrderDepotActionFlags depot_service_type) { SB(this->flags, 3, 4, depot_service_type); }
	/** Set what we are going to do in the depot. */
	inline void SetDepotExtraFlags(OrderDepotExtraFlags depot_extra_flags) { SB(this->flags, 8, 8, depot_extra_flags.base()); }
	/** Set waypoint flags. */
	inline void SetWaypointFlags(OrderWaypointFlags waypoint_flags) { SB(this->flags, 0, 3, waypoint_flags.base()); }

	/* Decouple / couple order parameters (OT_DECOUPLE / OT_GOTO_COUPLE / OT_WAIT_COUPLE).
	 * These order types are new, so we are free to define their flag bit fields.
	 * The whole 16 bit flags field is saved (see sl/order_sl.cpp,
	 * XSLFI_ORDER_FLAGS_EXTRA); OT_DECOUPLE uses the low 9 bits only, the high
	 * half is unused by it.
	 * OT_DECOUPLE flag layout:
	 *  bit 0    : decouple enabled (OrderDecoupleFlags).
	 *  bits 1-6 : boundary value (0..63).
	 *  bit 7    : the boundary is counted from the head (split after segment N)
	 *             instead of from the rear (release the last N segments).
	 *  bit 8    : an explicit boundary mode was chosen (R3R, 2026-09-27). While
	 *             this bit is clear the order is in the automatic mode and bits
	 *             1-7 are ignored. Old orders therefore keep their meaning
	 *             (value 0 = auto), while a newly chosen mode may select a value
	 *             of 0 without silently collapsing back to the automatic mode. */

	/**
	 * Get whether the decouple action of this order is enabled.
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline OrderDecoupleFlags GetDecouple() const { return (OrderDecoupleFlags)GB(this->flags, 0, 1); }
	/**
	 * R3R: Get the segment boundary value of a decouple order.
	 * With #GetDecoupleBoundaryMode() == Auto the value is always 0 and the order
	 * releases the last coupled-on segment. A segment is a powered chain that was
	 * coupled onto this train (its front vehicle carries the SegmentFront marker).
	 * When the train has no coupled-on segments, the decouple falls back to the
	 * native minimal-decouplable-unit heuristic.
	 * With #GetDecoupleFromHeadBoundary() clear the value is the number of
	 * trailing segments to release; with it set, the value is the head segment
	 * index n and the train is split between segment n and n + 1. A value of 0 is
	 * legal for an explicitly chosen mode (it is clamped to 1 by the boundary
	 * geometry helpers, i.e. it selects the nearest possible boundary).
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline uint8_t GetNumDecouple() const { return GB(this->flags, 1, 6); }
	/**
	 * R3R: Whether the decouple boundary of this order is measured from the head
	 * (split after segment n) instead of from the rear (release the last n
	 * segments). Only meaningful when #HasExplicitDecoupleBoundary() is set.
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline bool GetDecoupleFromHeadBoundary() const { return HasBit(this->flags, 7); }
	/**
	 * R3R: Whether this decouple order carries an explicitly chosen boundary mode.
	 * @return True when the player selected a boundary mode; false when the order
	 *         is in the automatic "release the last coupled-on segment" mode.
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline bool HasExplicitDecoupleBoundary() const { return HasBit(this->flags, 8); }
	/**
	 * R3R: Resolve the boundary mode of this decouple order.
	 * Orders written before the explicit boundary bit existed used a value of 0
	 * as the "auto" sentinel, so a zero value without that bit still means Auto.
	 * @return The mode; the boundary value is available via #GetNumDecouple().
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline DecoupleBoundaryMode GetDecoupleBoundaryMode() const
	{
		if (!this->HasExplicitDecoupleBoundary() && this->GetNumDecouple() == 0) return DecoupleBoundaryMode::Auto;
		return this->GetDecoupleFromHeadBoundary() ? DecoupleBoundaryMode::HeadBoundary : DecoupleBoundaryMode::TailSegments;
	}
	/**
	 * R3R: The boundary value to show to the player (and to prefill the query
	 * with). It is #GetNumDecouple() for explicit modes, but clamped to at least
	 * 1 because the boundary geometry always treated an explicit 0 as 1 - the
	 * stored 0 of orders saved before the clamp (or written by older builds)
	 * must never be presented as "0 segments". Auto mode returns 0.
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline uint8_t GetDecoupleBoundaryValue() const
	{
		const uint8_t value = this->GetNumDecouple();
		if (value == 0 && this->GetDecoupleBoundaryMode() != DecoupleBoundaryMode::Auto) return 1;
		return value;
	}
	/**
	 * Get the number of vehicles to couple onto. 0 means "no restriction".
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline uint8_t GetNumCouple() const { return GB(this->flags, 1, 7); }
	/**
	 * Get the load condition of the consist to couple onto.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline OrderCoupleLoadFlags GetCoupleLoad() const { return (OrderCoupleLoadFlags)GB(this->flags, 0, 2); }
	/**
	 * Is the destination of this GOTO_COUPLE order a depot rather than a station?
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline bool GetCoupleIsDepot() const { return HasBit(this->flags, 2); }
	/**
	 * R3R: Get the chain side this train is attached on when coupling.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline OrderCoupleSide GetCoupleSide() const { return static_cast<OrderCoupleSide>(GB(this->flags, 8, 2)); }
	/**
	 * Does this GOTO_COUPLE order specify a cargo type?
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline bool HasCoupleCargoType() const { return this->refit_cargo != CT_COUPLE_ANY_CARGO; }
	/**
	 * Get the cargo type the consist must carry to be coupled.
	 * @pre IsType(OT_GOTO_COUPLE) && HasCoupleCargoType().
	 */
	inline CargoType GetCoupleCargoType() const { return this->refit_cargo; }
	/**
	 * Does this GOTO_COUPLE order specify a trace restrict slot?
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline bool HasCoupleSlot() const { return this->GetCoupleSlot() != TraceRestrictSlotID::Invalid(); }
	/**
	 * Get the trace restrict slot the consist must be in to be coupled.
	 * @pre IsType(OT_GOTO_COUPLE).
	 * @return the slot, or #TraceRestrictSlotID::Invalid() if unrestricted.
	 */
	inline TraceRestrictSlotID GetCoupleSlot() const
	{
		return TraceRestrictSlotID(this->GetXDataLow());
	}

	/**
	 * Set whether the decouple action of this order is enabled.
	 * @param decouple Whether to decouple.
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline void SetDecouple(OrderDecoupleFlags decouple) { SB(this->flags, 0, 1, decouple); }
	/**
	 * R3R: Set the raw segment boundary value of a decouple order.
	 * With #HasExplicitDecoupleBoundary() clear the value has to be 0 (= auto);
	 * otherwise the value is a trailing segment count or a head boundary index as
	 * selected by #SetDecoupleBoundary. Use #SetDecoupleBoundary() rather than
	 * this setter so the mode stays consistent with the value.
	 * @param num_decouple The boundary value (0..63).
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline void SetNumDecouple(uint8_t num_decouple) { SB(this->flags, 1, 6, num_decouple); }
	/**
	 * R3R: Select which side of the train the decouple boundary is counted from.
	 * @param from_head True when the boundary splits the train after segment
	 *        `value` counted from the head; false when it releases the last
	 *        `value` segments counted from the rear.
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline void SetDecoupleFromHeadBoundary(bool from_head) { SB(this->flags, 7, 1, from_head ? 1 : 0); }
	/**
	 * R3R: Set the segment boundary of this decouple order.
	 * @param mode  The boundary mode; `value` is ignored for Auto.
	 * @param value The boundary value: trailing segment count (TailSegments) or
	 *        head segment index n, split between segment n and n + 1
	 *        (HeadBoundary). Valid range 0..63; a value of 0 is clamped to 1 so
	 *        that an explicitly chosen mode always reads back as (and behaves
	 *        as) the nearest possible boundary instead of "0 segments". An
	 *        explicit mode is never silently rewritten into the automatic mode.
	 * @pre IsType(OT_DECOUPLE).
	 */
	inline void SetDecoupleBoundary(DecoupleBoundaryMode mode, uint8_t value)
	{
		const uint8_t clamped = (value == 0) ? 1 : value;
		switch (mode) {
			case DecoupleBoundaryMode::Auto:
				ClrBit(this->flags, 8);
				this->SetDecoupleFromHeadBoundary(false);
				this->SetNumDecouple(0);
				break;
			case DecoupleBoundaryMode::TailSegments:
				SetBit(this->flags, 8);
				this->SetDecoupleFromHeadBoundary(false);
				this->SetNumDecouple(clamped);
				break;
			case DecoupleBoundaryMode::HeadBoundary:
				SetBit(this->flags, 8);
				this->SetDecoupleFromHeadBoundary(true);
				this->SetNumDecouple(clamped);
				break;
			case DecoupleBoundaryMode::End:
				break;
		}
	}
	/**
	 * Set the number of vehicles to couple onto. 0 means "no restriction".
	 * @param num_couple The number of vehicles to couple onto.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetNumCouple(uint8_t num_couple) { SB(this->flags, 1, 7, num_couple); }
	/**
	 * Set the load condition of the consist to couple onto.
	 * @param load The load condition.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetCoupleLoad(OrderCoupleLoadFlags load) { SB(this->flags, 0, 2, load); }
	/**
	 * Set whether the destination of this GOTO_COUPLE order is a depot.
	 * @param depot_target Whether the destination is a depot.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetCoupleIsDepot(bool depot_target) { SB(this->flags, 2, 1, depot_target); }
	/**
	 * R3R: Set the chain side this train is attached on when coupling.
	 * @param side The side (front = [this][target], rear = [target][this]).
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetCoupleSide(OrderCoupleSide side) { SB(this->flags, 8, 2, static_cast<uint8_t>(side)); }
	/**
	 * Set the trace restrict slot the consist must be in to be coupled.
	 * @param slot The slot to require, or #TraceRestrictSlotID::Invalid() to clear.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetCoupleSlot(TraceRestrictSlotID slot)
	{
		this->SetXDataLow(slot == TraceRestrictSlotID::Invalid() ? 0 : (uint16_t)slot.base());
	}
	/**
	 * Set the cargo type the consist must carry to be coupled.
	 * @param cargo The cargo type, or CT_COUPLE_ANY_CARGO for any.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetCoupleCargoType(CargoType cargo) { this->refit_cargo = cargo; }
	/**
	 * R3R: Does this GOTO_COUPLE / WAIT_COUPLE order temporarily join a couple group?
	 * @pre IsType(OT_GOTO_COUPLE) || IsType(OT_WAIT_COUPLE).
	 */
	inline bool HasCoupleTempGroup() const { return this->GetCoupleTempGroup() != INVALID_COUPLE_GROUP; }
	/**
	 * R3R: Get the couple group this GOTO_COUPLE / WAIT_COUPLE order temporarily joins.
	 *
	 * The train executing this order is, for as long as this order is the one it
	 * runs, treated as if the segment carrying the order also belonged to this
	 * group -- on top of the groups that segment really has (see
	 * R3RCoupleAllowed()) -- so it may couple onto a consist of that group, or of
	 * one of its sub groups (第 224 轮 / KI-336: the whitelist matches the direct
	 * line only, and this extra identity takes part in that comparison like any
	 * stored one).
	 * Nothing is written to the segment itself: the membership is derived from
	 * the order, and it is gone as soon as the order stops being current (i.e.
	 * after a successful coupling, see Couple() in train_cmd.cpp).
	 *
	 * A WAIT_COUPLE order (KI-225) carries the group for the *opposite*
	 * direction of the same handshake: the waiting consist declares which
	 * temporary group it may be picked up under, which is the only way for it to
	 * be reachable by a locomotive of another company (the cross-company gate
	 * compares the groups of both sides, see
	 * R3RCoupleGroupMasksAllowCrossCompany()).
	 *
	 * The group ID is stored in the high 16 bits of xdata as ID + 1, so 0 -- the
	 * value of every order in a savegame written before this feature -- means
	 * "join none", while group ID 0 stays usable.
	 *
	 * @pre IsType(OT_GOTO_COUPLE) || IsType(OT_WAIT_COUPLE).
	 * @return The group, or #INVALID_COUPLE_GROUP when no group is joined.
	 */
	inline CoupleGroupID GetCoupleTempGroup() const
	{
		const uint16_t raw = this->GetXDataHigh();
		return raw != 0 ? CoupleGroupID(static_cast<uint16_t>(raw - 1)) : INVALID_COUPLE_GROUP;
	}
	/**
	 * R3R: Set the couple group this GOTO_COUPLE / WAIT_COUPLE order temporarily joins.
	 * @param group The group to join, or #INVALID_COUPLE_GROUP to join none.
	 * @pre IsType(OT_GOTO_COUPLE) || IsType(OT_WAIT_COUPLE).
	 */
	inline void SetCoupleTempGroup(CoupleGroupID group)
	{
		this->SetXDataHigh(group == INVALID_COUPLE_GROUP ? 0 : static_cast<uint16_t>(group.base() + 1));
	}

	/**
	 * R3R (第 581 轮): does this coupling order start pairing *early*?
	 *
	 * 玩家口径（2026-12-10）：「前往挂接」命令可以带一个属性，表示"在这条命令之前的
	 * 某条命令 X 完成后就开始尝试建立配对锁，并把等挂列车的位置快照一起准备好"。
	 * 属性存在挂接命令自己身上（不新建订单类型、不插入隐藏行），指向 X 的索引。
	 *
	 * 存储：xdata2 的低 16 位存 X + 1，0 = 没有该属性。xdata2 在此之前没有任何
	 * OT_GOTO_COUPLE 使用者（见文件头 "xdata2 users" 清单），且它已经在存档里
	 * （order_sl.cpp 的 XSLFI_ORDER_EXTRA_DATA），所以不需要新字段、不升存档版本。
	 *
	 * 合法性（顺序、区间禁则）由 R3RCouplePrepAnchorValid() 判定，这里只存取。
	 * @pre IsType(OT_GOTO_COUPLE) for a meaningful answer.
	 */
	inline bool HasCouplePrepAnchor() const
	{
		return this->IsType(OT_GOTO_COUPLE) && this->GetXData2Low() != 0;
	}

	/**
	 * R3R (第 581 轮): the order index this coupling order prepares its pairing after.
	 * @pre IsType(OT_GOTO_COUPLE).
	 * @return The anchor order index, or #INVALID_VEH_ORDER_ID when the attribute is absent.
	 */
	inline VehicleOrderID GetCouplePrepAnchor() const
	{
		const uint16_t raw = this->GetXData2Low();
		return raw != 0 ? static_cast<VehicleOrderID>(raw - 1) : INVALID_VEH_ORDER_ID;
	}

	/**
	 * R3R (第 581 轮): set (or clear) the "prepare pairing after order X" attribute.
	 * @param anchor The anchor order index, or #INVALID_VEH_ORDER_ID to clear.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetCouplePrepAnchor(VehicleOrderID anchor)
	{
		this->SetXData2Low(anchor == INVALID_VEH_ORDER_ID ? 0 : static_cast<uint16_t>(anchor + 1));
	}

	/**
	 * R3R (第 619 轮): does this coupling order carry the "与被挂列车重连运行" attribute?
	 *
	 * When set (active side only), the air range behind this order is auto-filled from the
	 * trip record of the reconnected consist: stations visited and the load/unload settings
	 * that affect the cargo flow graph. Filled orders count in the cargo flow table but
	 * remain filler/padding orders for timetables and are still skipped when driving.
	 *
	 * Storage: bit 5 of xflags (the station-order R3R markers only apply to OT_GOTO_STATION,
	 * and OT_GOTO_COUPLE only exists in train order lists, so the bit is free here);
	 * xflags is already saved with the XSLFI_TIMETABLE_EXTRA extension.
	 *
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline bool HasCoupleRecoupleRun() const
	{
		return this->IsType(OT_GOTO_COUPLE) && HasBit(this->GetXFlags(), 5);
	}

	/**
	 * R3R (第 619 轮): set/clear the "与被挂列车重连运行" attribute.
	 * @param recouple_run Whether the order carries the attribute.
	 * @pre IsType(OT_GOTO_COUPLE).
	 */
	inline void SetCoupleRecoupleRun(bool recouple_run)
	{
		if (HasBit(this->GetXFlags(), 5) == recouple_run && this->extra != nullptr) return;
		AssignBit(this->GetXFlagsRef(), 5, recouple_run);
	}

	/**
	 * Set variable we have to compare.
	 * @param condition_variable The new variable to compare on.
	 */
	inline void SetConditionVariable(OrderConditionVariable condition_variable) { SB(this->dest.value, 11, 5, to_underlying(condition_variable)); }

	/**
	 * Set the comparator to use.
	 * @param condition_comparator The new comparator to compare with.
	 */
	inline void SetConditionComparator(OrderConditionComparator condition_comparator) { SB(this->type, 5, 3, to_underlying(condition_comparator)); }

	/**
	 * Get the order to skip to.
	 * @param order_id The new order to skip to.
	 */
	inline void SetConditionSkipToOrder(VehicleOrderID order_id) { this->flags = order_id; }

	/**
	 * Set the value to base the skip on.
	 * @param value The new value to compare against.
	 */
	inline void SetConditionValue(uint16_t value) { SB(this->dest.value, 0, 11, value); }
	/** Set counter for the 'jump xx% of times' option */
	inline void SetJumpCounter(int8_t jump_counter) { SB(this->GetXDataRef(), 0, 8, jump_counter); }
	/** Set counter operation */
	inline void SetCounterOperation(uint8_t op) { SB(this->flags, 0, 8, op); }
	/** Set condition station ID */
	inline void SetConditionStationID(StationID st) { this->SetXData2Low(st + 1); }
	/** Set condition via station ID */
	inline void SetConditionViaStationID(StationID st) { this->SetXDataHigh(st + 2); }
	/** Clear condition via station ID */
	inline void ClearConditionViaStation() { this->SetXDataHigh(0); }
	/** Set condition dispatch scheduled ID */
	inline void SetConditionDispatchScheduleID(uint16_t slot) { this->SetXDataLow(slot); }

	/* As conditional orders write their "skip to" order all over the flags, we cannot check the
	 * flags to find out if timetabling is enabled. However, as conditional orders are never
	 * autofilled we can be sure that any non-zero values for their wait_time and travel_time are
	 * explicitly set (but travel_time is actually unused for conditionals). */

	inline bool IsSlotCounterOrder() const { return this->IsType(OT_COUNTER) || this->IsType(OT_SLOT) || this->IsType(OT_SLOT_GROUP); }

	/** Does this order not have any associated travel or wait times */
	inline bool HasNoTimetableTimes() const { return this->IsSlotCounterOrder() || this->IsType(OT_LABEL) || this->IsType(OT_COUPLE_END); }

	/**
	 * R3R (KI-391): does a wait time apply to this order?
	 *
	 * #OT_DECOUPLE is an instant command (like signing a path token): it neither
	 * waits nor travels, so it must never carry a timetable time. Every other
	 * order type keeps the upstream behaviour.
	 * @return \c true iff a wait time is meaningful for this order.
	 */
	inline bool HasWaitTimetableTime() const { return !this->HasNoTimetableTimes() && !this->IsType(OT_DECOUPLE); }

	/**
	 * R3R (KI-391): does a travel time apply to this order?
	 *
	 * #OT_WAIT_COUPLE only waits for a coupling partner and never travels, while
	 * #OT_GOTO_COUPLE travels to the partner (and may wait there once arrived).
	 * @return \c true iff a travel time is meaningful for this order.
	 */
	inline bool HasTravelTimetableTime() const
	{
		return !this->HasNoTimetableTimes() && !this->IsType(OT_DECOUPLE) && !this->IsType(OT_WAIT_COUPLE);
	}

	/**
	 * Does this order have an explicit wait time set?
	 * @return \c true iff the wait time has been set.
	 */
	inline bool IsWaitTimetabled() const
	{
		if (this->HasNoTimetableTimes()) return true;
		return (this->IsType(OT_CONDITIONAL) || this->IsType(OT_GOTO_DEPOT)) ? HasBit(this->GetXFlags(), 0) : HasBit(this->flags, 3);
	}

	/**
	 * Does this order have an explicit travel time set?
	 * @return \c true iff the travel time has been set.
	 */
	inline bool IsTravelTimetabled() const
	{
		if (this->HasNoTimetableTimes()) return true;
		return this->IsType(OT_CONDITIONAL) ? this->travel_time > 0 : HasBit(this->flags, 7);
	}

	/**
	 * Get the time in ticks a vehicle should wait at the destination or 0 if it's not timetabled.
	 * @return The wait time when explicitly timetabled, otherwise \c 0.
	 */
	inline TimetableTicks GetTimetabledWait() const { return this->IsWaitTimetabled() ? this->wait_time : 0; }
	/**
	 * Get the time in ticks a vehicle should take to reach the destination or 0 if it's not timetabled.
	 * @return The travel time when explicitly timetabled, otherwise \c 0.
	 */
	inline TimetableTicks GetTimetabledTravel() const { return this->IsTravelTimetabled() ? this->travel_time : 0; }
	/**
	 * Get the time in ticks a vehicle will probably wait at the destination (timetabled or not).
	 * @return The raw wait time.
	 */
	inline TimetableTicks GetWaitTime() const { return this->wait_time; }
	/**
	 * Get the time in ticks a vehicle will probably take to reach the destination (timetabled or not).
	 * @return The raw travel time.
	 */
	inline TimetableTicks GetTravelTime() const { return this->travel_time; }

	/**
	 * Get the maximum speed in km-ish/h a vehicle is allowed to reach on the way to the
	 * destination.
	 * @return maximum speed.
	 */
	inline uint16_t GetMaxSpeed() const { return this->max_speed; }

	/**
	 * Set if the wait time is explicitly timetabled (unless the order is conditional).
	 * @param timetabled Whether the conditional order's wait time is explicitly timetabled.
	 */
	inline void SetWaitTimetabled(bool timetabled)
	{
		if (this->HasNoTimetableTimes()) return;
		if (this->IsType(OT_CONDITIONAL) || this->IsType(OT_GOTO_DEPOT)) {
			if (this->extra == nullptr && !timetabled) return;
			AssignBit(this->GetXFlagsRef(), 0, timetabled);
		} else {
			AssignBit(this->flags, 3, timetabled);
		}
	}

	/**
	 * Set if the travel time is explicitly timetabled (unless the order is conditional).
	 * @param timetabled Whether the conditional order's travel time is explicitly timetabled.
	 */
	inline void SetTravelTimetabled(bool timetabled)
	{
		if (!this->IsType(OT_CONDITIONAL) && !this->HasNoTimetableTimes()) AssignBit(this->flags, 7, timetabled);
	}

	/**
	 * Set the time in ticks to wait at the destination.
	 * @param time Time to set as wait time.
	 */
	inline void SetWaitTime(TimetableTicks time) { this->wait_time = time;  }

	/**
	 * Set the time in ticks to take for travelling to the destination.
	 * @param time Time to set as travel time.
	 */
	inline void SetTravelTime(TimetableTicks time) { this->travel_time = time; }

	/**
	 * Set the maximum speed in km-ish/h a vehicle is allowed to reach on the way to the
	 * destination.
	 * @param speed Speed to be set.
	 */
	inline void SetMaxSpeed(uint16_t speed) { this->max_speed = speed; }

	/** Does this order have a fixed wait time? */
	inline bool IsWaitFixed() const { return HasBit(this->GetXFlags(), 1); }

	/** Set if the wait time is fixed */
	inline void SetWaitFixed(bool fixed)
	{
		if (fixed != this->IsWaitFixed()) AssignBit(this->GetXFlagsRef(), 1, fixed);
	}

	/** Does this order have a fixed travel time? */
	inline bool IsTravelFixed() const { return HasBit(this->GetXFlags(), 4); }

	/** Set if the travel time is fixed */
	inline void SetTravelFixed(bool fixed)
	{
		if (!this->IsType(OT_CONDITIONAL) && fixed != IsTravelFixed()) AssignBit(this->GetXFlagsRef(), 4, fixed);
	}

	/** Get the leave type */
	inline OrderLeaveType GetLeaveType() const { return (OrderLeaveType)GB(this->GetXFlags(), 2, 2); }

	/** Set the leave type */
	inline void SetLeaveType(OrderLeaveType leave_type)
	{
		if (leave_type != this->GetLeaveType()) SB(this->GetXFlagsRef(), 2, 2, leave_type);
	}

	/** Get the road vehicle travel direction */
	inline DiagDirection GetRoadVehTravelDirection() const { return (DiagDirection)((GB(this->GetXFlags(), 5, 3) - 1) & 0xFF); }

	/** Set the road vehicle travel direction */
	inline void SetRoadVehTravelDirection(DiagDirection dir)
	{
		if (dir != this->GetRoadVehTravelDirection()) SB(this->GetXFlagsRef(), 5, 3, (to_underlying(dir) + 1) & 0x7);
	}

	/**
	 * Get the occupancy value
	 * @return occupancy
	 */
	inline uint8_t GetOccupancy() const { return this->occupancy; }

	/**
	 * Set the occupancy value
	 * @param occupancy The occupancy to set
	 */
	inline void SetOccupancy(uint8_t occupancy) { this->occupancy = occupancy; }

	bool UseOccupancyValueForAverage() const;

	bool ShouldStopAtStation(StationID last_station_visited, StationID station, bool waypoint) const;
	bool ShouldStopAtStation(const Vehicle *v, StationID station, bool waypoint) const;
	bool CanLeaveWithCargo(bool has_cargo, CargoType cargo) const;

	TileIndex GetLocation(const Vehicle *v, bool airport = false) const; ///< R3R (KI-619): \a v may be nullptr for an ownerless schedule.
	TileIndex GetAuxiliaryLocation(bool secondary = false) const;

	/**
	 * Checks if travel_time and wait_time apply to this order and if they are timetabled.
	 * @return \c true iff the travel and wait time are timetabled whenever possible.
	 */
	inline bool IsCompletelyTimetabled() const
	{
		/* R3R (KI-391): #OT_DECOUPLE never carries a timetable time at all and
		 * #OT_WAIT_COUPLE only carries a wait time, so neither can be "missing"
		 * the travel time that the upstream check below demands. */
		if (this->IsType(OT_DECOUPLE)) return true;
		if (this->IsType(OT_WAIT_COUPLE)) return this->IsWaitTimetabled();
		if (!this->IsTravelTimetabled() && !this->IsType(OT_CONDITIONAL)) return false;
		if (!this->IsWaitTimetabled() && this->IsType(OT_GOTO_STATION) &&
				!(this->GetNonStopType() & ONSF_NO_STOP_AT_DESTINATION_STATION)) {
			return false;
		}
		return true;
	}

	inline int GetDispatchScheduleIndex() const
	{
		return this->extra != nullptr ? (int)this->extra->dispatch_index - 1 : -1;
	}

	inline void SetDispatchScheduleIndex(int schedule_index)
	{
		if (schedule_index != this->GetDispatchScheduleIndex()) {
			this->CheckExtraInfoAlloced();
			this->extra->dispatch_index = (uint16_t)(schedule_index + 1);
		}
	}

	inline bool IsScheduledDispatchOrder(bool require_wait_timetabled) const
	{
		return this->extra != nullptr && this->extra->dispatch_index > 0 && (!require_wait_timetabled || this->IsWaitTimetabled());
	}

	/** Get order colour */
	inline Colours GetColour() const
	{
		uint8_t value = this->extra != nullptr ? this->extra->colour : 0;
		return (Colours)(value - 1);
	}

	/** Set order colour */
	inline void SetColour(Colours colour)
	{
		if (colour != this->GetColour()) {
			this->CheckExtraInfoAlloced();
			this->extra->colour = ((uint8_t)colour) + 1;
		}
	}

	inline OrderSlotSubType GetSlotSubType() const
	{
		return (OrderSlotSubType)GB(this->flags, 0, 8);
	}

	inline OrderSlotGroupSubType GetSlotGroupSubType() const
	{
		return (OrderSlotGroupSubType)GB(this->flags, 0, 8);
	}

	inline OrderLabelSubType GetLabelSubType() const
	{
		return (OrderLabelSubType)GB(this->flags, 0, 8);
	}

	inline void SetLabelSubType(OrderLabelSubType subtype)
	{
		SB(this->flags, 0, 8, subtype);
	}

	inline OrderLabelError GetLabelError() const
	{
		assert(this->GetLabelSubType() == OLST_ERROR);
		return (OrderLabelError)this->dest.base();
	}

	inline void SetLabelError(OrderLabelError err)
	{
		assert(this->GetLabelSubType() == OLST_ERROR);
		this->dest = DestinationID{to_underlying(err)};
	}

	const char *GetLabelText() const;
	void SetLabelText(std::string_view text);

	void AssignOrder(const Order &other);
	bool Equals(const Order &other) const;
	bool IsDerivedFrom(const Order &other) const;

	uint16_t MapOldOrder() const;
	void ConvertFromOldSavegame();
};

struct OrderPoolItem : OrderPool::PoolItem<&_order_pool> {
	Order order{};
	OrderPoolItem *next = nullptr; ///< Pointer to next order. If nullptr, end of list
	uint32_t next_ref = 0;

	/** Make sure the item isn't zeroed. */
	OrderPoolItem(OrderID index) : PoolItemBase(index) {}
	/** Make sure the right destructor is called as well! */
	~OrderPoolItem() {}
};

void InsertOrder(Vehicle *v, Order &&new_o, VehicleOrderID sel_ord);
void DeleteOrder(Vehicle *v, VehicleOrderID sel_ord);

/* R3R (KI-541): restore the "every GOTO_COUPLE is followed by COUPLE_END" invariant. */
void R3REnsureCoupleEndOrders(Vehicle *v);

struct CargoMaskedStationIDVector {
	CargoTypes cargo_mask;
	StationIDVector station;

	CargoMaskedStationIDVector(CargoTypes cargo_mask)
			: cargo_mask(cargo_mask) {}

	CargoMaskedStationIDVector(CargoTypes cargo_mask, StationIDVector station)
			: cargo_mask(cargo_mask), station(station) {}
};

struct CargoStationIDVectorSet {
private:
	CargoMaskedStationIDVector first;
	std::vector<CargoMaskedStationIDVector> more;

public:
	CargoStationIDVectorSet()
			: first(ALL_CARGOTYPES) {}

	const StationIDVector& Get(CargoType cargo) const
	{
		if (first.cargo_mask.Test(cargo)) return first.station;
		for (size_t i = 0; i < more.size(); i++) {
			if (more[i].cargo_mask.Test(cargo)) return more[i].station;
		}
		NOT_REACHED();
	}

	void FillNextStoppingStation(const Vehicle *v, const OrderList *o, const Order *first = nullptr, uint hops = 0);
};

template <typename F> CargoTypes FilterCargoMask(F filter_func, CargoTypes cargo_mask = ALL_CARGOTYPES)
{
	CargoTypes output_mask = cargo_mask;
	for (CargoType cargo : cargo_mask) {
		if (!filter_func(cargo)) output_mask.Reset(cargo);
	}
	return output_mask;
}

template <typename T, typename F> T CargoMaskValueFilter(CargoTypes &cargo_mask, F filter_func)
{
	CargoType first_cargo_id = cargo_mask.FindFirstBit();
	T value = filter_func(first_cargo_id);
	CargoTypes other_cargo_mask = cargo_mask;
	other_cargo_mask.Reset(first_cargo_id);
	for (CargoType cargo : other_cargo_mask) {
		if (value != filter_func(cargo)) cargo_mask.Reset(cargo);
	}
	return value;
}

struct DispatchSlot {
	uint32_t offset = 0;
	uint16_t flags = 0;
	DispatchSlotRouteID route_id = 0;

	bool operator<(const DispatchSlot &other) const
	{
		return this->offset < other.offset;
	}

	/**
	 * Flag bit numbers for scheduled_dispatch_flags
	 */
	enum ScheduledDispatchSlotFlags {
		SDSF_REUSE_SLOT                           = 0,  ///< Allow this slot to be used more than once
		SDSF_FIRST_TAG                            = 8,  ///< First tag flag
		SDSF_LAST_TAG                             = 11, ///< Last tag flag
	};

	static constexpr uint16_t PERMITTED_FLAG_MASK = GetBitMaskSC<uint16_t>(SDSF_REUSE_SLOT, 1) |
			GetBitMaskFL<uint16_t>(SDSF_FIRST_TAG, SDSF_LAST_TAG);
};

struct DispatchSchedule {
	static constexpr uint DEPARTURE_TAG_COUNT = 4;

	struct PositionBackup {
		StateTicks scheduled_dispatch_start_tick;
		int32_t scheduled_dispatch_last_dispatch;
	};

	enum class SupplementaryNameType : uint16_t {
		DepartureTag = 0, ///< Departure slot tag
		RouteID      = 1, ///< Route ID
	};

	static inline uint32_t SupplementaryNameKey(SupplementaryNameType name_type, uint16_t id)
	{
		return (static_cast<uint32_t>(to_underlying(name_type)) << 16) | id;
	}

	static inline SupplementaryNameType TypeFromSupplementaryNameKey(uint32_t key)
	{
		return static_cast<SupplementaryNameType>(key >> 16);
	}

	static inline uint16_t IDFromSupplementaryNameKey(uint32_t key)
	{
		return static_cast<uint16_t>(key & 0xFFFF);
	}

private:
	friend NamedSaveLoadTable GetDispatchScheduleDescription();         ///< Saving and loading of dispatch schedules

	std::vector<DispatchSlot> scheduled_dispatch;                       ///< Scheduled dispatch slots
	StateTicks scheduled_dispatch_start_tick = StateTicks{-1};          ///< Scheduled dispatch start tick
	uint32_t scheduled_dispatch_duration = 0;                           ///< Scheduled dispatch duration
	int32_t scheduled_dispatch_last_dispatch = INVALID_SCHEDULED_DISPATCH_OFFSET; ///< Last vehicle dispatched offset
	int32_t scheduled_dispatch_max_delay = 0;                           ///< Maximum allowed delay
	uint8_t scheduled_dispatch_flags = 0;                               ///< Flags

	std::string name;                                                   ///< Name of dispatch schedule
	btree::btree_map<uint32_t, std::string> supplementary_names;        ///< Supplementary name strings

	/**
	 * Flag bit numbers for scheduled_dispatch_flags
	 */
	enum ScheduledDispatchFlags {
		SDF_REUSE_SLOTS                           = 0,  ///< Allow each dispatch slot to be used more than once
	};

public:
	/**
	 * Get the vector of all scheduled dispatch slot
	 * @return  first scheduled dispatch
	 */
	inline const std::vector<DispatchSlot> &GetScheduledDispatch() const { return this->scheduled_dispatch; }
	inline std::vector<DispatchSlot> &GetScheduledDispatchMutable() { return this->scheduled_dispatch; }

	void SetScheduledDispatch(std::vector<DispatchSlot> dispatch_list);
	void AddScheduledDispatch(uint32_t offset, uint16_t slot_flags, DispatchSlotRouteID route_id);
	void RemoveScheduledDispatch(uint32_t offset);
	void ResortDispatchOffsets();
	uint32_t AdjustScheduledDispatchOffset(uint32_t offset, int32_t adjust) const;
	void AdjustScheduledDispatch(int32_t adjust);
	void ClearScheduledDispatch() { this->scheduled_dispatch.clear(); }
	bool UpdateScheduledDispatchToDate(StateTicks now);
	void UpdateScheduledDispatch(const Vehicle *v);

	/**
	 * Set the scheduled dispatch duration, in scaled tick
	 * @param  duration  New duration
	 */
	inline void SetScheduledDispatchDuration(uint32_t duration) { this->scheduled_dispatch_duration = duration; }

	/**
	 * Get the scheduled dispatch duration, in scaled tick
	 * @return  scheduled dispatch duration
	 */
	inline uint32_t GetScheduledDispatchDuration() const { return this->scheduled_dispatch_duration; }

	/**
	 * Set the scheduled dispatch start
	 * @param  start_ticks New start ticks
	 */
	inline void SetScheduledDispatchStartTick(StateTicks start_tick)
	{
		this->scheduled_dispatch_start_tick = start_tick;
	}

	/**
	 * Get the scheduled dispatch start date, in absolute scaled tick
	 * @return  scheduled dispatch start date
	 */
	inline StateTicks GetScheduledDispatchStartTick() const { return this->scheduled_dispatch_start_tick; }

	/**
	 * Whether the scheduled dispatch setting is valid
	 * @return  scheduled dispatch start date fraction
	 */
	inline bool IsScheduledDispatchValid() const { return this->scheduled_dispatch_duration > 0; }

	/**
	 * Set the scheduled dispatch last dispatch offset, in scaled tick
	 * @param  duration  New last dispatch offset
	 */
	inline void SetScheduledDispatchLastDispatch(int32_t offset) { this->scheduled_dispatch_last_dispatch = offset; }

	/**
	 * Get the scheduled dispatch last dispatch offset, in scaled tick
	 * @return  scheduled dispatch last dispatch
	 */
	inline int32_t GetScheduledDispatchLastDispatch() const { return this->scheduled_dispatch_last_dispatch; }

	/**
	 * Set the scheduled dispatch maximum allowed delay, in scaled tick
	 * @param  delay  New maximum allow delay
	 */
	inline void SetScheduledDispatchDelay(int32_t delay) { this->scheduled_dispatch_max_delay = delay; }

	/**
	 * Get whether to re-use dispatch slots
	 * @return  whether dispatch slots are re-used
	 */
	inline bool GetScheduledDispatchReuseSlots() const { return HasBit(this->scheduled_dispatch_flags, SDF_REUSE_SLOTS); }

	/**
	 * Set whether to re-use dispatch slots
	 * @param  delay  New maximum allow delay
	 */
	inline void SetScheduledDispatchReuseSlots(bool reuse_slots) { AssignBit(this->scheduled_dispatch_flags, SDF_REUSE_SLOTS, reuse_slots); }

	/**
	 * Get the scheduled dispatch maximum allowed delay, in scaled ticks
	 * @return  scheduled dispatch last dispatch
	 */
	inline int32_t GetScheduledDispatchDelay() const { return this->scheduled_dispatch_max_delay; }

	/**
	 * Reset any state which should be cleared when cloning the schedule, e.g. to another vehicle.
	 */
	inline void ResetStateAfterClone()
	{
		this->SetScheduledDispatchLastDispatch(INVALID_SCHEDULED_DISPATCH_OFFSET);
		this->UpdateScheduledDispatch(nullptr);
	}

	inline PositionBackup BackupPosition() const
	{
		return PositionBackup{ this->scheduled_dispatch_start_tick, this->scheduled_dispatch_last_dispatch };
	}

	inline void RestorePosition(PositionBackup backup)
	{
		this->scheduled_dispatch_start_tick = backup.scheduled_dispatch_start_tick;
		this->scheduled_dispatch_last_dispatch = backup.scheduled_dispatch_last_dispatch;
	}

	inline std::string &ScheduleName() { return this->name; }
	inline const std::string &ScheduleName() const { return this->name; }

	std::string_view GetSupplementaryName(SupplementaryNameType name_type, uint16_t id) const;
	void SetSupplementaryName(SupplementaryNameType name_type, uint16_t id, std::string name);
	bool RemoveSupplementaryName(SupplementaryNameType name_type, uint16_t id);
	btree::btree_map<uint32_t, std::string> &GetSupplementaryNameMap() { return this->supplementary_names; }
	const btree::btree_map<uint32_t, std::string> &GetSupplementaryNameMap() const { return this->supplementary_names; }

	template <typename F>
	void IterateRouteIDNames(F handler) const
	{
		const auto &names = this->supplementary_names;
		auto iter = names.lower_bound(SupplementaryNameKey(DispatchSchedule::SupplementaryNameType::RouteID, 1));
		for (; iter != names.end() && DispatchSchedule::TypeFromSupplementaryNameKey(iter->first) == DispatchSchedule::SupplementaryNameType::RouteID; ++iter) {
			uint16_t route_id = DispatchSchedule::IDFromSupplementaryNameKey(iter->first);
			if (route_id >= INVALID_DISPATCH_SLOT_ROUTE_ID) break;
			handler(static_cast<DispatchSlotRouteID>(route_id), iter->second);
		}
	}

	std::vector<std::pair<DispatchSlotRouteID, std::string_view>> GetSortedRouteIDNames() const;

	bool HasSupplementaryNameOfType(SupplementaryNameType name_type) const
	{
		auto iter = this->supplementary_names.lower_bound(SupplementaryNameKey(name_type, 0));
		return iter != this->supplementary_names.end() && TypeFromSupplementaryNameKey(iter->first) == name_type;
	}
};

static_assert(DispatchSchedule::DEPARTURE_TAG_COUNT == 1 + (DispatchSlot::SDSF_LAST_TAG - DispatchSlot::SDSF_FIRST_TAG));

/**
 * Iterator to iterate orders
 * Does not support deletion/inserting orders
 */
template <typename T>
struct OrderIterator {
private:
	T *ptr;

public:
	typedef Order value_type;
	typedef Order *pointer;
	typedef Order &reference;
	typedef size_t difference_type;
	typedef std::forward_iterator_tag iterator_category;

	explicit OrderIterator(T *ptr) : ptr(ptr) {}

	bool operator==(const OrderIterator &other) const { return this->ptr == other.ptr; }
	T * operator*() const { return this->ptr; }

	OrderIterator & operator++()
	{
		this->ptr++;
		return *this;
	}
};

/**
 * Iterable ensemble of contiguous orders
 */
template <typename T>
struct OrderIterateWrapper {
private:
	T *begin_ptr;
	T *end_ptr;

public:
	OrderIterateWrapper(T *begin_ptr, T *end_ptr) : begin_ptr(begin_ptr), end_ptr(end_ptr) {}
	OrderIterator<T> begin() { return OrderIterator<T>(this->begin_ptr); }
	OrderIterator<T> end() { return OrderIterator<T>(this->end_ptr); }
	bool empty() { return this->begin_ptr == this->end_ptr; }
};

/**
 * Shared order list linking together the linked list of orders and the list
 *  of vehicles sharing this order list.
 */
struct OrderList : OrderListPool::PoolItem<&_orderlist_pool> {
private:
	friend void AfterLoadVehiclesPhase1(bool part_of_load); ///< For instantiating the shared vehicle chain
	friend NamedSaveLoadTable GetOrderListDescription(); ///< Saving and loading of order lists.
	friend upstream_sl::SaveLoadTable upstream_sl::GetOrderListDescription(); ///< Saving and loading of order lists.
	template <typename T>
	friend class upstream_sl::SlOrders;
	friend void Ptrs_ORDL(); ///< Saving and loading of order lists.

	std::vector<Order> orders;        ///< Order list.

	Colours route_overlay_colour = Colours::White;

	/* R3R (第 418 轮): schedule metadata managed by the schedule pool window. Kept
	 * in a separate sparse chunk (R3SM) so the ORDL layout stays untouched: old
	 * savegames load with an empty name / no owner / private visibility, and old
	 * executables simply skip that chunk. */
	std::string r3r_name;                       ///< User supplied schedule name, empty when unnamed.
	CompanyID r3r_owner = CompanyID::Invalid(); ///< Company owning this schedule, invalid when not known yet.
	bool r3r_public = false;                    ///< Whether other companies may point their trains at this schedule.

	VehicleOrderID num_manual_orders = 0; ///< NOSAVE: How many manually added orders are there in the list.
	uint num_vehicles = 0;                ///< NOSAVE: Number of vehicles that share this order list.
	Vehicle *first_shared = nullptr;      ///< NOSAVE: pointer to the first vehicle in the shared order chain.

	Ticks timetable_duration{};           ///< NOSAVE: Total timetabled duration of the order list.
	Ticks total_duration{};               ///< NOSAVE: Total (timetabled or not) duration of the order list.

	std::vector<DispatchSchedule> dispatch_schedules{}; ///< Scheduled dispatch schedules

public:
	/**
	 * Default constructor producing an invalid order list.
	 * @param index index of the list within the order list pool
	 */
	OrderList(OrderListID index) : PoolItemBase(index) {}

	/**
	 * Create an order list with the order for the given vehicle.
	 * @param index index of the list within the order list pool
	 * @param order Rvalue reference to the order.
	 * @param v any vehicle using this orderlist
	 */
	OrderList(OrderListID index, OrderPoolItem *chain, Vehicle *v) : PoolItemBase(index)
	{
		for (OrderPoolItem *o = chain; o != nullptr; o = o->next) {
			this->orders.emplace_back(std::move(o->order)); // Move order contents into vector
		}
		this->Initialize(v);
	}

	/**
	 * Create an order list with the given single order for the given vehicle.
	 *  @param order single order to use
	 *  @param v any vehicle using this orderlist
	 */
	OrderList(OrderListID index, Order &&order, Vehicle *v) : PoolItemBase(index)
	{
		this->orders.emplace_back(std::move(order)); // Move order contents into vector
		this->Initialize(v);
	}

	/**
	 * Create an order list with the given order vector for the given vehicle.
	 *  @param order single order to use
	 *  @param v any vehicle using this orderlist
	 */
	OrderList(OrderListID index, std::vector<Order> &&orders, Vehicle *v) : PoolItemBase(index)
	{
		this->orders = std::move(orders);
		this->Initialize(v);
	}

	/** Destructor. Invalidates OrderList for re-usage by the pool. */
	~OrderList() {}

	void CopyOrderListContents(const OrderList &other);

	void Initialize(Vehicle *v);

	void RecalculateTimetableDuration();

	/**
	 * Get the first order of the order chain.
	 * @return the first order of the chain.
	 */
	inline const Order *GetFirstOrder() const { return this->orders.empty() ? nullptr : &(this->orders.front()); }
	inline Order *GetFirstOrder() { return const_cast<Order *>(const_cast<const OrderList *>(this)->GetFirstOrder()); }

	/**
	 * Get a certain order of the order chain.
	 * @param index zero-based index of the order.
	 * @return the order at position index.
	 */
	const Order *GetOrderAt(VehicleOrderID index) const
	{
		if (index >= this->orders.size()) return nullptr;
		return &(this->orders[index]);
	}
	inline Order *GetOrderAt(VehicleOrderID index) { return const_cast<Order *>(const_cast<const OrderList *>(this)->GetOrderAt(index)); }

	/**
	 * Get the index of an order of the order chain, or INVALID_VEH_ORDER_ID.
	 * @param order order to get the index of.
	 * @return the position index of the given order, or INVALID_VEH_ORDER_ID.
	 */
	VehicleOrderID GetIndexOfOrder(const Order *order) const
	{
		if (order >= this->orders.data() && order < this->orders.data() + this->orders.size()) {
			return order - this->orders.data();
		}
		return INVALID_VEH_ORDER_ID;
	}

	std::vector<Order> &GetOrderVector() { return this->orders; }
	const std::vector<Order> &GetOrderVector() const { return this->orders; }

	/**
	 * Get the last order of the order chain.
	 * @return the last order of the chain.
	 */
	inline const Order *GetLastOrder() const { return this->orders.empty() ? nullptr : &(this->orders.back()); }

	/**
	 * Get the order after the given one or the first one, if the given one is the
	 * last one.
	 * @param cur Order to find the next one for.
	 * @return Next order.
	 */
	inline const Order *GetNext(const Order *curr) const
	{
		curr++;
		if (curr == this->orders.data() + this->orders.size()) curr = this->orders.data();
		return curr;
	}

	/**
	 * Get the order after the given one or nullptr, if the given one is the
	 * last one.
	 * @param curr Order to find the next one for.
	 * @return Next order.
	 */
	inline const Order *GetNextNoWrap(const Order *curr) const
	{
		curr++;
		if (curr == this->orders.data() + this->orders.size()) curr = nullptr;
		return curr;
	}

	void AdvanceOrderWithIndex(const Order *&order, VehicleOrderID &index) const
	{
		order++;
		if (order == this->orders.data() + this->orders.size()) {
			order = this->orders.data();
			index = 0;
		} else {
			index++;
		}
	}

	/**
	 * Get number of orders in the order list.
	 * @return number of orders in the chain.
	 */
	inline VehicleOrderID GetNumOrders() const { return static_cast<VehicleOrderID>(this->orders.size()); }

	/**
	 * Get number of manually added orders in the order list.
	 * @return number of manual orders in the chain.
	 */
	inline VehicleOrderID GetNumManualOrders() const { return this->num_manual_orders; }

	CargoMaskedStationIDVector GetNextStoppingStation(const Vehicle *v, CargoTypes cargo_mask, const Order *first = nullptr, uint hops = 0) const;
	const Order *GetNextDecisionNode(const Order *next, uint hops, CargoTypes &cargo_mask) const;

	void InsertOrderAt(Order &&new_order, VehicleOrderID index);
	void DeleteOrderAt(VehicleOrderID index);
	void MoveOrders(VehicleOrderID from, VehicleOrderID to, uint16_t count);

	/**
	 * Is this a shared order list?
	 * @return whether this order list is shared among multiple vehicles
	 */
	inline bool IsShared() const { return this->num_vehicles > 1; };

	/**
	 * Get the first vehicle of this vehicle chain.
	 * @return the first vehicle of the chain.
	 */
	inline Vehicle *GetFirstSharedVehicle() const { return this->first_shared; }

	/**
	 * Return the number of vehicles that share this orders list
	 * @return the count of vehicles that use this shared orders list
	 */
	inline uint GetNumVehicles() const { return this->num_vehicles; }

	/* R3R (第 418 轮 排程池): accessors for the schedule metadata.
	 * A schedule no vehicle points at is called a "loose" (ownerless) schedule. Such a
	 * list cannot ask any vehicle who owns it, so the owning company is stored in the
	 * OrderList itself; for a schedule which is in use the owner of the shared chain is
	 * authoritative and GetR3RScheduleOwner() falls back to it. */
	inline bool IsR3RLooseSchedule() const { return this->first_shared == nullptr && this->num_vehicles == 0; }
	inline const std::string &GetR3RScheduleName() const { return this->r3r_name; }
	inline void SetR3RScheduleName(const std::string &name) { this->r3r_name = name; }
	inline bool IsR3RSchedulePublic() const { return this->r3r_public; }
	inline void SetR3RSchedulePublic(bool is_public) { this->r3r_public = is_public; }
	inline CompanyID GetR3RScheduleStoredOwner() const { return this->r3r_owner; }
	inline void SetR3RScheduleStoredOwner(CompanyID owner) { this->r3r_owner = owner; }
	CompanyID GetR3RScheduleOwner() const;

	/**
	 * Adds the given vehicle to this shared order list.
	 * @note This is supposed to be called after the vehicle has been inserted
	 *       into the shared vehicle chain.
	 * @param v vehicle to add to the list
	 */
	inline void AddVehicle([[maybe_unused]] Vehicle *v) { ++this->num_vehicles; }

	void RemoveVehicle(Vehicle *v);

	bool IsCompleteTimetable() const;

	/**
	 * Gets the total duration of the vehicles timetable or INVALID_TICKS is the timetable is not complete.
	 * @return total timetable duration or INVALID_TICKS for incomplete timetables
	 */
	inline Ticks GetTimetableTotalDuration() const { return this->IsCompleteTimetable() ? this->timetable_duration : INVALID_TICKS; }

	/**
	 * Gets the known duration of the vehicles timetable even if the timetable is not complete.
	 * @return known timetable duration
	 */
	inline Ticks GetTimetableDurationIncomplete() const { return this->timetable_duration; }

	/**
	 * Gets the known duration of the vehicles orders, timetabled or not.
	 * @return  known order duration.
	 */
	inline Ticks GetTotalDuration() const { return this->total_duration; }

	/**
	 * Must be called if an order's timetable is changed to update internal book keeping.
	 * @param delta By how many ticks has the timetable duration changed
	 */
	void UpdateTimetableDuration(Ticks delta) { this->timetable_duration += delta; }

	/**
	 * Must be called if an order's timetable is changed to update internal book keeping.
	 * @param delta By how many ticks has the total duration changed
	 */
	void UpdateTotalDuration(Ticks delta) { this->total_duration += delta; }

	void FreeChain(bool keep_orderlist = false);

#ifdef WITH_ASSERT
	void DebugCheckSanity() const;
#endif

	inline std::vector<DispatchSchedule> &GetScheduledDispatchScheduleSet() { return this->dispatch_schedules; }
	inline const std::vector<DispatchSchedule> &GetScheduledDispatchScheduleSet() const { return this->dispatch_schedules; }

	inline uint GetScheduledDispatchScheduleCount() const { return (uint)this->dispatch_schedules.size(); }

	inline DispatchSchedule &GetDispatchScheduleByIndex(uint index) { return this->dispatch_schedules[index]; }
	inline const DispatchSchedule &GetDispatchScheduleByIndex(uint index) const { return this->dispatch_schedules[index]; }

	Colours GetRouteOverlayColour() const
	{
		return this->route_overlay_colour;
	}

	void SetRouteOverlayColour(Colours colour)
	{
		this->route_overlay_colour = colour;
	}

	/**
	 * Returns an iterable ensemble of orders
	 * @return an iterable ensemble of orders
	 */
	OrderIterateWrapper<const Order> Orders(VehicleOrderID from = 0) const { return OrderIterateWrapper<const Order>(this->orders.data() + from, this->orders.data() + this->orders.size()); }
	OrderIterateWrapper<Order> Orders(VehicleOrderID from = 0) { return OrderIterateWrapper<Order>(this->orders.data() + from, this->orders.data() + this->orders.size()); }
};

void UpdateOrderUIOnDateChange();

/* ===================== R3R (第 581 轮): 提前配对锚点 =====================
 *
 * 语义：一条 OT_GOTO_COUPLE 命令可以记一个"锚点" X（同一张表里的某条订单）。
 * 列车跑完 X 之后、开到这条挂接命令之前，就进入「等待配对窗口」：
 *   - 每 tick 跑一次配对扫描（用挂接命令自己的目的地 / 临时分组筛候选）；
 *   - 没有配对锁就停住，不推进、不订路；
 *   - 锁建立后照常开去挂接，快照随锁一起建立（无需单独处理）。
 *
 * 判定放在 order_cmd.cpp（编辑期校验）与 train_cmd.cpp（运行期），
 * 这三个声明是两者的公共入口。
 */

/**
 * R3R (第 581 轮): is @p couple_index allowed to use @p anchor as its prep anchor?
 *
 * 由玩家拍板的口径（D4 + E2 + D6）：
 *  - 锚点必须是"前往"类命令：车站 / 路点 / 车库；
 *  - 沿**环**从锚点的下一条走到挂接命令的前一条，不得出现解挂、等挂、
 *    另一条挂接命令、条件跳转；
 *  - 挂接命令本身不得是车库型（`GetCoupleIsDepot()`）；
 *  - 环距离必须 >= 1。
 *
 * @param list          The order list both indices belong to.
 * @param couple_index  Index of the OT_GOTO_COUPLE order.
 * @param anchor_index  Candidate anchor index.
 * @return True when the anchor is legal for that coupling order.
 */
bool R3RCouplePrepAnchorValid(const OrderList *list, VehicleOrderID couple_index, VehicleOrderID anchor_index);

/**
 * R3R (第 581 轮): is the anchor stored on @p couple_index still legal?
 * Same rules as above, reading the index out of the order itself.
 */
bool R3RCouplePrepAnchorValid(const OrderList *list, VehicleOrderID couple_index);

/**
 * R3R (第 581 轮): re-validate every stored anchor of @p list, clearing the ones
 * which an edit has invalidated (deleted anchor order, forbidden order moved in
 * between, coupling order turned into a depot target, ...).
 *
 * Must be called after any structural edit of the list (insert / delete / move).
 */
void R3RRecalcCouplePrepAnchors(OrderList *list);

/**
 * R3R (第 581 轮): find the coupling order whose prep anchor is @p index.
 * Used by the order list drawing to append "为命令M 提前准备配对" to the anchor row.
 * @return The coupling order index, or #INVALID_VEH_ORDER_ID when no order anchors there.
 */
VehicleOrderID R3RCouplePrepAnchorUser(const OrderList *list, VehicleOrderID index);

/**
 * R3R (第 581 轮): is this train (any car of the chain) currently inside a
 * "prepare the coupling early" window, i.e. past its anchor order and not yet at
 * the coupling order? Defined in train_cmd.cpp; used by the vehicle status text.
 * @param v Any vehicle; non-train types and non-front engines answer false.
 */
bool R3RTrainInCouplePrepWindow(const Vehicle *v);



/**
 * R3R (KI-541): is the order at @p index part of an "air" range?
 *
 * An air range is the span between a #OT_GOTO_COUPLE order and the #OT_COUPLE_END
 * marker that follows it. Those orders are a record of where the segment would run
 * (and where a locomotive would pick it up); they are drawn greyed out and are never
 * executed. The marker itself is not a command either.
 *
 * Walking backwards to the nearest boundary keeps this well defined even when the
 * list was edited: an order belongs to the range when the closest #OT_GOTO_COUPLE is
 * nearer (backwards) than the closest #OT_COUPLE_END. A marker without a preceding
 * #OT_GOTO_COUPLE is an orphan and only makes itself air, never the whole list.
 *
 * @param list  Order list to inspect.
 * @param index Order index to test.
 * @return True when the order is a placeholder and must not be executed.
 */
/**
 * R3R (第 619 轮): the opening #OT_GOTO_COUPLE order of the air range that contains
 * @p index, or nullptr when the order is not inside a range (or the range has no
 * opening marker before it). The marker itself and the opening order are not inside.
 */
inline const Order *R3RGetCoupleAirRangeOpener(const OrderList *list, VehicleOrderID index)
{
	if (list == nullptr) return nullptr;
	const uint num = list->GetNumOrders();
	if (num == 0 || index >= num) return nullptr;

	const Order *const self = list->GetOrderAt(index);
	if (self == nullptr) return nullptr;
	if (self->IsType(OT_COUPLE_END) || self->IsType(OT_GOTO_COUPLE)) {
		/* The marker itself belongs to the range; the opening order does not. Walking
		 * backwards resolves which range (if any) a COUPLE_END stands for. */
		if (self->IsType(OT_GOTO_COUPLE)) return nullptr;
	}

	for (uint step = 1; step < num; step++) {
		const Order *const o = list->GetOrderAt((VehicleOrderID)((index + num - step) % num));
		if (o == nullptr) return nullptr;
		if (o->IsType(OT_GOTO_COUPLE)) return o;
		if (o->IsType(OT_COUPLE_END)) return nullptr;
	}
	return nullptr;
}

inline bool R3RIsCoupleAirOrder(const OrderList *list, VehicleOrderID index)
{
	if (list == nullptr) return false;
	const uint num = list->GetNumOrders();
	if (num == 0 || index >= num) return false;

	const Order *const self = list->GetOrderAt(index);
	if (self == nullptr) return false;
	if (self->IsType(OT_COUPLE_END)) return true;

	for (uint step = 1; step < num; step++) {
		const Order *const o = list->GetOrderAt((VehicleOrderID)((index + num - step) % num));
		if (o == nullptr) return false;
		if (o->IsType(OT_GOTO_COUPLE)) return true;
		if (o->IsType(OT_COUPLE_END)) return false;
	}
	return false;
}

/**
 * R3R (第 619 轮): is this order inside an air range whose opening #OT_GOTO_COUPLE carries
 * the "重连运行" attribute? Such orders are the auto-filled trip record of the reconnected
 * consist: they count in the cargo flow graph but stay filler orders for timetables and
 * are still skipped when driving.
 */
inline bool R3RIsCoupleRecoupleRunOrder(const OrderList *list, VehicleOrderID index)
{
	const Order *const opener = R3RGetCoupleAirRangeOpener(list, index);
	return opener != nullptr && opener->HasCoupleRecoupleRun();
}

/** R3R (第 619 轮): index of the first #OT_GOTO_COUPLE carrying the recouple-run attribute, or INVALID. */
inline VehicleOrderID R3RFindCoupleRecoupleRunIndex(const OrderList *list)
{
	if (list == nullptr) return INVALID_VEH_ORDER_ID;
	const uint num = list->GetNumOrders();
	for (uint i = 0; i < num; i++) {
		const Order *const o = list->GetOrderAt((VehicleOrderID)i);
		if (o != nullptr && o->IsType(OT_GOTO_COUPLE) && o->HasCoupleRecoupleRun()) return (VehicleOrderID)i;
	}
	return INVALID_VEH_ORDER_ID;
}

/** R3R (第 418 轮 排程池): maximum byte length of a schedule name. */
constexpr size_t R3R_SCHEDULE_NAME_MAX_BYTES = 128;

/**
 * R3R (第 418 轮 排程池): may @p company point its vehicles at @p list?
 *
 * The owning company always may; a public schedule may be used by every company; a
 * schedule which records no owner at all (older savegame) is never locked away.
 *
 * @param list    Schedule to test, may be nullptr.
 * @param company Company which wants to use the schedule.
 * @return True when the schedule is usable by that company.
 */
bool R3RScheduleAccessibleBy(const OrderList *list, CompanyID company);

#endif /* ORDER_BASE_H */
