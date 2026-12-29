/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file second_hand_market.cpp R3R (round 644): second-hand market core logic and commands. */

#include "stdafx.h"
#include "second_hand_market.h"
#include "second_hand_market_cmd.h"

#include "company_base.h"
#include "company_func.h"
#include "core/pool_func.hpp"
#include "couple_group.h"
#include "group.h"
#include "order_base.h"
#include "order_func.h"
#include "station_base.h"
#include "train.h"
#include "vehicle_base.h"
#include "vehicle_gui.h"
#include "window_func.h"

#include <algorithm>
#include <unordered_set>
#include <vector>

#include "table/strings.h"

#include "safeguards.h"

MarketListingPool _market_listing_pool("MarketListing");
INSTANTIATE_POOL_METHODS(MarketListing)

/** @return whether every vehicle of the chain of \a v belongs to \a company. */
static bool R3RMarketChainAllOwned(const Vehicle *v, CompanyID company)
{
	if (v == nullptr) return false;
	for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->owner != company) return false;
	}
	return true;
}

Money R3RMarketScrapValue(const Vehicle *v)
{
	if (v == nullptr) return 0;
	Money value = 0;
	for (const Vehicle *u = v; u != nullptr; u = u->Next()) value += u->value;
	return value;
}

bool R3RMarketVehicleCanList(const Vehicle *v, CompanyID company)
{
	if (v == nullptr || !Company::IsValidID(company)) return false;
	if (v->Previous() != nullptr || !v->IsPrimaryVehicle()) return false;
	if (HasBit(v->subtype, GVSF_VIRTUAL)) return false;
	if (v->owner != company) return false;
	if (!R3RMarketChainAllOwned(v, company)) return false;
	if (v->vehstatus.Test(VehState::Crashed) || !v->vehstatus.Test(VehState::Stopped)) return false;
	if (v->cur_speed != 0) return false;
	for (const Vehicle *u = v; u != nullptr; u = u->Next()) {
		if (u->vehstatus.Test(VehState::Crashed)) return false;
	}
	return true;
}

bool R3RMarketListingDisplayable(const MarketListing *m)
{
	if (m == nullptr || !Company::IsValidID(m->seller)) return false;
	const Vehicle *const v = Vehicle::GetIfValid(m->vehicle);
	if (v == nullptr || v->Previous() != nullptr || !v->IsPrimaryVehicle()) return false;
	return v->owner == m->seller;
}

bool R3RMarketListingIsBuyable(const MarketListing *m, CompanyID buyer)
{
	if (m == nullptr || !Company::IsValidID(buyer) || !Company::IsValidID(m->seller)) return false;
	if (buyer == m->seller) return false;
	if (m->price < 0) return false;
	const Vehicle *const v = Vehicle::GetIfValid(m->vehicle);
	if (v == nullptr) return false;
	return R3RMarketVehicleCanList(v, m->seller);
}

/**
 * R3R (round 647): is this vehicle chain currently put up for sale on the
 * second-hand market? A listed vehicle must not be started (or otherwise
 * driven) by the seller while the listing is live.
 */
bool R3RMarketIsVehicleListed(VehicleID vehicle)
{
	for (const MarketListing *m : MarketListing::Iterate()) {
		if (m->vehicle == vehicle && R3RMarketListingDisplayable(m)) return true;
	}
	return false;
}

void R3RMarketPruneInvalid()
{
	std::vector<MarketListingID> dead;
	for (MarketListing *m : MarketListing::Iterate()) {
		if (!R3RMarketListingDisplayable(m)) {
			dead.push_back(m->index);
			continue;
		}
		if (m->price < 0) m->price = 0;
		if (m->offer_buyer != CompanyID::Invalid() &&
				(!Company::IsValidID(m->offer_buyer) || m->offer_buyer == m->seller)) {
			m->offer_buyer = CompanyID::Invalid();
			m->offer_price = 0;
		} else if (m->offer_price < 0) {
			m->offer_price = 0;
		}
	}
	for (const MarketListingID id : dead) delete MarketListing::GetIfValid(id);
}

void R3RMarketReset()
{
	std::vector<MarketListingID> all;
	for (MarketListing *m : MarketListing::Iterate()) all.push_back(m->index);
	for (const MarketListingID id : all) delete MarketListing::GetIfValid(id);
}

/**
 * R3R (round 644): drop any listing which pointed at \a vehicle.
 * Called from Vehicle::PreDestructor() so a vehicle sold or deleted through the
 * normal depot path can never leave a stale listing behind whose recycled
 * VehicleID could later match an unrelated vehicle. Declared by hand in
 * vehicle.cpp to avoid another header change.
 */
void R3RMarketForgetVehicle(VehicleID vehicle)
{
	std::vector<MarketListingID> dead;
	for (MarketListing *m : MarketListing::Iterate()) {
		if (m->vehicle == vehicle) dead.push_back(m->index);
	}
	for (const MarketListingID id : dead) delete MarketListing::GetIfValid(id);
}

uint64_t R3RMarketStateChecksum()
{
	std::vector<const MarketListing *> rows;
	for (const MarketListing *m : MarketListing::Iterate()) rows.push_back(m);
	std::sort(rows.begin(), rows.end(), [](const MarketListing *a, const MarketListing *b) {
		return a->index < b->index;
	});

	uint64_t hash = 0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(rows.size());
	auto mix = [&hash](uint64_t x) {
		hash ^= x + 0x9E3779B97F4A7C15ull + (hash << 6) + (hash >> 2);
	};
	for (const MarketListing *m : rows) {
		mix(static_cast<uint64_t>(m->index.base()) + 0x100);
		mix(static_cast<uint64_t>(m->vehicle.base()) + 0x200);
		mix(static_cast<uint64_t>(m->seller.base()) + 0x300);
		mix(static_cast<uint64_t>(m->price.base()) + 0x400);
		mix(static_cast<uint64_t>(m->offer_buyer.base()) + 0x500);
		mix(static_cast<uint64_t>(m->offer_price.base()) + 0x600);
	}
	return hash;
}

static MarketListing *R3RMarketGet(uint32_t index)
{
	if (index >= MarketListingID::End().base()) return nullptr;
	return MarketListing::GetIfValid(MarketListingID(static_cast<uint16_t>(index)));
}

/**
 * R3R (round 644): transfer a whole vehicle chain to another company.
 *
 * The chain keeps its position and layout. Everything which ties the chain to
 * the seller is reset as if the vehicles had been built new by the buyer:
 *  - schedules / orders / borrow-park state are detached from the seller;
 *  - segment traits (name / group / unit number) are cleared and fresh unit
 *    numbers are taken from the buyer's pool;
 *  - couple group membership is cleared (implicit group);
 *  - group statistics and the company unit number pools are moved over.
 */
static void R3RMarketTransferChain(Vehicle *head, CompanyID seller, CompanyID buyer)
{
	std::vector<Vehicle *> chain;
	for (Vehicle *u = head; u != nullptr; u = u->Next()) chain.push_back(u);
	std::unordered_set<const Vehicle *> chain_set(chain.begin(), chain.end());

	std::vector<Vehicle *> seg_heads;
	if (head->type == VehicleType::Train) {
		for (Vehicle *u : chain) {
			if (u == head || Train::From(u)->IsSegmentFront()) seg_heads.push_back(u);
		}
	} else {
		seg_heads.push_back(head);
	}

	if (head->type == VehicleType::Train) R3RReleaseCouplePair(Train::From(head), "market-sold");

	/* Release dispatch-pool slots and detach every schedule from the seller. */
	for (Vehicle *u : chain) {
		/* R3R (第 653 轮, KI-881): 按领取归属精确归还坑位（旧逻辑按排程跨站盲放）。 */
		if ((u->r3r_follow_pool && u->r3r_follow_orders != nullptr) ||
				u->r3r_pool_orders != nullptr ||
				u->r3r_pool_schedule != R3R_POOL_CLAIM_NO_SCHEDULE) {
			(void)R3RReleaseDispatchPoolClaim(u, "market-sold");
		}

		if (u->orders != nullptr || u->orders_backup != nullptr || u->IsR3RFollower() ||
				u->r3r_orders_borrowed || u->r3r_follow_pool || u->r3r_pool_orders != nullptr) {
			DeleteVehicleOrders(u, false, true);
		}
		if (u->orders_backup != nullptr) {
			OrderList *const backup = u->orders_backup;
			u->orders_backup = nullptr;
			backup->FreeChain(false);
		}

		u->r3r_follow_orders = nullptr;
		u->r3r_follow_owner = VehicleID::Invalid();
		u->r3r_follow_pool = false;
		u->r3r_pool_orders = nullptr;
		/* R3R (第 654 轮): 卖车时分配得排程一并脱离（表本身留在池里/属原主）。 */
		u->r3r_assigned_orders = nullptr;
		u->r3r_pool_real_index = INVALID_VEH_ORDER_ID;
		u->r3r_pool_implicit_index = INVALID_VEH_ORDER_ID;
		u->r3r_pool_timetable_index = INVALID_VEH_ORDER_ID;
		u->r3r_pool_schedule = R3R_POOL_CLAIM_NO_SCHEDULE;
		u->r3r_pool_station = R3R_POOL_CLAIM_NO_STATION;
		u->r3r_pool_yard = R3R_POOL_CLAIM_NO_YARD;
		u->r3r_orders_borrowed = false;
		u->orders_backup_real_index = INVALID_VEH_ORDER_ID;
		u->orders_backup_implicit_index = INVALID_VEH_ORDER_ID;
		u->orders_backup_timetable_index = INVALID_VEH_ORDER_ID;
		u->cur_real_order_index = 0;
		u->cur_implicit_order_index = 0;
		u->cur_timetable_order_index = INVALID_VEH_ORDER_ID;
		u->current_order.Free();
		u->SetDestTile(INVALID_TILE);
		u->dispatch_records.clear();
		if (u->type == VehicleType::Train) {
			Train *const t = Train::From(u);
			t->lookahead.reset();
			t->r3r_parked = false;
		}
		u->r3r_couple_target = VehicleID::Invalid();
		u->r3r_couple_requester = VehicleID::Invalid();
		u->r3r_couple_snap_tile = INVALID_TILE;
		u->couple_groups = COUPLE_GROUP_MASK_NONE;
	}

	/* Collect the old segment IDs and their old unit numbers before the rows are cleared. */
	std::vector<uint16_t> seg_ids;
	std::vector<UnitID> old_numbers;
	auto add_old_number = [&old_numbers](UnitID n) {
		if (n == 0 || n == UINT16_MAX) return;
		if (std::find(old_numbers.begin(), old_numbers.end(), n) == old_numbers.end()) old_numbers.push_back(n);
	};
	for (Vehicle *u : chain) {
		add_old_number(u->unitnumber);
		add_old_number(u->unitnumber_backup);
		if (u->r3r_segment_id != R3R_SEGMENT_NONE) {
			if (std::find(seg_ids.begin(), seg_ids.end(), u->r3r_segment_id) == seg_ids.end()) {
				seg_ids.push_back(u->r3r_segment_id);
			}
		}
	}
	for (const uint16_t id : seg_ids) {
		const R3RSegmentRecord *const row = R3RSegmentGet(id);
		if (row != nullptr) add_old_number(row->unitnumber);
	}
	for (const uint16_t id : seg_ids) {
		R3RSegmentRecord *const row = R3RSegmentGet(id);
		if (row == nullptr) continue;
		row->orders = nullptr;
		row->real_index = INVALID_VEH_ORDER_ID;
		row->implicit_index = INVALID_VEH_ORDER_ID;
		row->timetable_index = INVALID_VEH_ORDER_ID;
		row->orders_borrowed = false;
		row->unitnumber = 0;
		row->name.clear();
		row->group_id = DEFAULT_GROUP;
	}

	/* Remove the vehicles from the seller's group statistics. */
	for (Vehicle *u : chain) {
		if (u->group_id == GroupID::Invalid()) u->group_id = DEFAULT_GROUP;
	}
	if (head->IsPrimaryVehicle()) GroupStatistics::CountVehicle(head, -1);
	for (Vehicle *u : chain) {
		if (u->IsEngineCountable()) GroupStatistics::CountEngine(u, -1);
	}

	/* Release the seller's unit numbers unless another vehicle of the seller still uses one. */
	Company *const seller_co = Company::Get(seller);
	for (const UnitID n : old_numbers) {
		bool used_elsewhere = false;
		for (const Vehicle *w : Vehicle::Iterate()) {
			if (w->owner != seller || w->type != head->type) continue;
			if (chain_set.find(w) != chain_set.end()) continue;
			if (w->unitnumber == n) {
				used_elsewhere = true;
				break;
			}
		}
		if (!used_elsewhere) seller_co->freeunits[head->type].ReleaseID(n);
	}

	/* Reset all per-vehicle traits and change the owner. */
	for (Vehicle *u : chain) {
		u->unitnumber = 0;
		u->unitnumber_backup = 0;
		u->name.clear();
		u->name_backup.clear();
		u->group_id = DEFAULT_GROUP;
		u->group_id_backup = GroupID::Invalid();
		u->couple_groups = COUPLE_GROUP_MASK_NONE;
		u->owner = buyer;
		u->colourmap = PAL_NONE;
		u->InvalidateNewGRFCache();
		u->InvalidateImageCache();
		u->Vehicle::UpdateViewport(true);
	}

	/* Allocate fresh numbers from the buyer's pool, one per segment head. */
	Company *const buyer_co = Company::Get(buyer);
	std::vector<std::pair<Vehicle *, UnitID>> fresh;
	for (Vehicle *s : seg_heads) {
		UnitID n = buyer_co->freeunits[head->type].NextID();
		if (n == UINT16_MAX) {
			n = 0;
		} else {
			buyer_co->freeunits[head->type].UseID(n);
		}
		fresh.emplace_back(s, n);
		s->unitnumber = n;
		if (s->r3r_segment_id != R3R_SEGMENT_NONE) {
			R3RSegmentRecord *const row = R3RSegmentGet(s->r3r_segment_id);
			if (row != nullptr) {
				row->unitnumber = n;
				row->name.clear();
				row->group_id = DEFAULT_GROUP;
			}
		}
	}

	UnitID head_number = fresh.empty() ? 0 : fresh[0].second;
	if (head->type == VehicleType::Train && seg_heads.size() >= 2) {
		/* Keep the control segment and carry its traits on the chain head, exactly
		 * like the borrow layer expects. */
		Vehicle *ctrl = seg_heads[0];
		for (Vehicle *s : seg_heads) {
			if (Train::From(s)->r3r_priority < Train::From(ctrl)->r3r_priority) ctrl = s;
		}
		UnitID ctrl_number = 0;
		for (const auto &entry : fresh) {
			if (entry.first == ctrl) { ctrl_number = entry.second; break; }
		}
		head_number = ctrl_number;
		if (ctrl != head) {
			head->unitnumber = ctrl_number;
			/* Park the chain head's own segment number so the borrow sync keeps it. */
			head->unitnumber_backup = (fresh[0].first == head) ? fresh[0].second : 0;
		}
	}
	head->unitnumber = head_number;

	/* Add the vehicles to the buyer's group statistics. */
	for (Vehicle *u : chain) {
		if (u->IsEngineCountable()) GroupStatistics::CountEngine(u, 1);
	}
	if (head->IsPrimaryVehicle()) GroupStatistics::CountVehicle(head, 1);
	GroupStatistics::UpdateAutoreplace(seller);
	GroupStatistics::UpdateAutoreplace(buyer);
	InvalidateVehicleListWindows(head->type);
	InvalidateWindowData(WindowClass::VehicleDepot, head->tile.base());
	SetWindowDirty(WindowClass::Company, seller);
	SetWindowDirty(WindowClass::Company, buyer);
	SetWindowDirty(WindowClass::ReplaceVehicle, head->type);
	SetWindowDirty(WindowClass::VehicleView, head->index.base());
	InvalidateWindowData(WindowClass::VehicleDetails, head->index);
	InvalidateWindowData(WindowClass::VehicleOrders, head->index);
	InvalidateVehicleTickCaches();
}

CommandCost CmdR3RMarketList(DoCommandFlags flags, uint32_t veh_index, Money price)
{
	if (price < 0) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_PRICE);
	Vehicle *const v = Vehicle::GetIfValid(VehicleID(veh_index));
	if (v == nullptr) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_LISTING);
	if (v->owner != _current_company) return CommandCost(STR_ERROR_R3R_MARKET_NOT_YOURS);
	if (!R3RMarketChainAllOwned(v, _current_company)) return CommandCost(STR_ERROR_R3R_MARKET_CHAIN_NOT_OWNED);
	if (!R3RMarketVehicleCanList(v, _current_company)) return CommandCost(STR_ERROR_R3R_MARKET_VEHICLE_NOT_STOPPED);

	for (const MarketListing *m : MarketListing::Iterate()) {
		if (m->seller == _current_company && m->vehicle == v->index && R3RMarketListingDisplayable(m)) {
			return CommandCost(STR_ERROR_R3R_MARKET_ALREADY_LISTED);
		}
	}

	if (!MarketListing::CanAllocateItem()) return CommandCost(STR_ERROR_CAN_T_DO_THIS);

	if (flags.Test(DoCommandFlag::Execute)) {
		R3RMarketPruneInvalid();
		MarketListing *const m = MarketListing::Create();
		m->vehicle = v->index;
		m->seller = _current_company;
		m->price = price;
		m->offer_buyer = CompanyID::Invalid();
		m->offer_price = 0;
		InvalidateWindowClassesData(WindowClass::R3RSecondHandMarket, 0);
	}
	return CommandCost();
}

CommandCost CmdR3RMarketWithdraw(DoCommandFlags flags, uint32_t listing_index)
{
	MarketListing *const m = R3RMarketGet(listing_index);
	if (m == nullptr) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_LISTING);
	if (m->seller != _current_company) return CommandCost(STR_ERROR_R3R_MARKET_NOT_YOURS);

	if (flags.Test(DoCommandFlag::Execute)) {
		delete m;
		InvalidateWindowClassesData(WindowClass::R3RSecondHandMarket, 0);
	}
	return CommandCost();
}

CommandCost CmdR3RMarketSetPrice(DoCommandFlags flags, uint32_t listing_index, Money price)
{
	if (price < 0) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_PRICE);
	MarketListing *const m = R3RMarketGet(listing_index);
	if (m == nullptr) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_LISTING);
	if (m->seller != _current_company) return CommandCost(STR_ERROR_R3R_MARKET_NOT_YOURS);

	if (flags.Test(DoCommandFlag::Execute)) {
		m->price = price;
		InvalidateWindowClassesData(WindowClass::R3RSecondHandMarket, 0);
	}
	return CommandCost();
}

CommandCost CmdR3RMarketOffer(DoCommandFlags flags, uint32_t listing_index, Money offer_price)
{
	if (offer_price < 0) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_PRICE);
	MarketListing *const m = R3RMarketGet(listing_index);
	if (m == nullptr) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_LISTING);
	if (m->seller == _current_company) return CommandCost(STR_ERROR_R3R_MARKET_OWN_LISTING);
	if (!R3RMarketListingIsBuyable(m, _current_company)) return CommandCost(STR_ERROR_R3R_MARKET_BUY_FAILED);

	if (flags.Test(DoCommandFlag::Execute)) {
		m->offer_buyer = _current_company;
		m->offer_price = offer_price;
		InvalidateWindowClassesData(WindowClass::R3RSecondHandMarket, 0);
	}
	return CommandCost();
}

CommandCost CmdR3RMarketRespondOffer(DoCommandFlags flags, uint32_t listing_index, bool accept)
{
	MarketListing *const m = R3RMarketGet(listing_index);
	if (m == nullptr) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_LISTING);
	if (m->seller != _current_company) return CommandCost(STR_ERROR_R3R_MARKET_NOT_YOURS);
	if (m->offer_buyer == CompanyID::Invalid() || !Company::IsValidID(m->offer_buyer) || m->offer_buyer == m->seller) {
		return CommandCost(STR_ERROR_R3R_MARKET_NO_OFFER);
	}
	if (m->offer_price < 0) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_PRICE);

	if (flags.Test(DoCommandFlag::Execute)) {
		if (accept) m->price = m->offer_price;
		m->offer_buyer = CompanyID::Invalid();
		m->offer_price = 0;
		InvalidateWindowClassesData(WindowClass::R3RSecondHandMarket, 0);
	}
	return CommandCost();
}

CommandCost CmdR3RMarketBuy(DoCommandFlags flags, uint32_t listing_index)
{
	MarketListing *const m = R3RMarketGet(listing_index);
	if (m == nullptr) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_LISTING);
	if (m->seller == _current_company) return CommandCost(STR_ERROR_R3R_MARKET_OWN_LISTING);
	if (!R3RMarketListingIsBuyable(m, _current_company)) return CommandCost(STR_ERROR_R3R_MARKET_BUY_FAILED);

	Vehicle *const head = Vehicle::GetIfValid(m->vehicle);
	if (head == nullptr) return CommandCost(STR_ERROR_R3R_MARKET_INVALID_LISTING);

	const CompanyID seller = m->seller;
	const Money price = m->price;
	CommandCost cost(ExpensesType::Other, price);

	if (flags.Test(DoCommandFlag::Execute)) {
		R3RMarketTransferChain(head, seller, _current_company);
		SubtractMoneyFromCompany(seller, CommandCost(ExpensesType::Other, -price));
		delete m;
		InvalidateWindowClassesData(WindowClass::R3RSecondHandMarket, 0);
	}
	return cost;
}
