/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file second_hand_market.h R3R (round 644): the second-hand vehicle market. */

#ifndef SECOND_HAND_MARKET_H
#define SECOND_HAND_MARKET_H

#include "company_type.h"
#include "core/pool_type.hpp"
#include "money_type.h"
#include "vehicle_type.h"
#include "core/pool_type.hpp"
#include <cstdint>

struct Vehicle;

/** Pool ID type of a market listing. */
struct MarketListingIDTag : public PoolIDTraits<uint16_t, 0xFFF0, 0xFFFF> {};
using MarketListingID = PoolID<MarketListingIDTag>;

/** Sentinel for "no market listing". */
static constexpr MarketListingID INVALID_MARKET_LISTING{0xFFFF};

struct MarketListing;
/** Pool of all market listings. */
using MarketListingPool = Pool<MarketListing, MarketListingID, 64>;
extern MarketListingPool _market_listing_pool;

/**
 * One second-hand market listing.
 *
 * The listing only references the chain head by its VehicleID; the vehicle
 * itself stays exactly where it is. Vehicle IDs are recycled by the pool, so
 * every consumer must re-validate the referenced vehicle (see
 * R3RMarketListingDisplayable() / R3RMarketListingIsBuyable()).
 */
struct MarketListing : MarketListingPool::PoolItem<&_market_listing_pool> {
	VehicleID vehicle = VehicleID::Invalid();      ///< Head of the offered vehicle chain.
	CompanyID seller = CompanyID::Invalid();       ///< Company offering the vehicle.
	Money price = 0;                               ///< Asking price.
	CompanyID offer_buyer = CompanyID::Invalid();  ///< Buyer who made the latest offer, or invalid.
	Money offer_price = 0;                         ///< Latest offer amount.

	MarketListing(MarketListingID index) : PoolItemBase(index) {}
};

/**
 * The scrap value ("废铁价") of a vehicle chain: the sum of the current
 * `value` of every vehicle in the chain. This is the same amount the native
 * sell command refunds for the chain.
 */
Money R3RMarketScrapValue(const Vehicle *v);

/**
 * May \a company put \a v on the market?
 *
 * Requires a chain head which is a primary vehicle, is stopped (and not
 * moving), and whose whole chain belongs to \a company. The whole-chain owner
 * check is what implements "a multi-segment chain must have every segment
 * owned by the selling company".
 */
bool R3RMarketVehicleCanList(const Vehicle *v, CompanyID company);

/**
 * Can this listing be shown in the market list? (Seller valid, referenced
 * vehicle still exists and is still a chain head owned by the seller.)
 */
bool R3RMarketListingDisplayable(const MarketListing *m);

/**
 * May \a buyer buy this listing right now?
 */
bool R3RMarketListingIsBuyable(const MarketListing *m, CompanyID buyer);

/** Remove listings whose vehicle/seller no longer exists or no longer matches. */
void R3RMarketPruneInvalid();

/** Forget every listing (called at the start of a savegame load). */
void R3RMarketReset();

/** A deterministic checksum of all listings for the R3R sync checksum. */
uint64_t R3RMarketStateChecksum();

#endif /* SECOND_HAND_MARKET_H */
