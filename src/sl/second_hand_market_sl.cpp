/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file second_hand_market_sl.cpp R3R (round 644): save/load of the second-hand market. */

#include "../stdafx.h"
#include "../second_hand_market.h"

#include "../company_base.h"
#include "../vehicle_base.h"

#include "saveload.h"

#include "../safeguards.h"

static const NamedSaveLoad _market_listing_desc[] = {
	NSL("vehicle",     SLE_VAR(MarketListing, vehicle, SLE_UINT32)),
	NSL("seller",      SLE_VAR(MarketListing, seller, SLE_UINT8)),
	NSL("price",       SLE_VAR(MarketListing, price, SLE_INT64)),
	NSL("offer_buyer", SLE_VAR(MarketListing, offer_buyer, SLE_UINT8)),
	NSL("offer_price", SLE_VAR(MarketListing, offer_price, SLE_INT64)),
};

static void Load_R3MK()
{
	SaveLoadTableData slt = SlTableHeaderOrRiff(_market_listing_desc);

	int index;
	while ((index = SlIterateArray()) != -1) {
		MarketListing *m = MarketListing::CreateAtIndex(MarketListingID(static_cast<uint16_t>(index)));
		SlObjectLoadFiltered(m, slt);
		if (!Company::IsValidID(m->seller) || !Vehicle::IsValidID(m->vehicle)) {
			delete m;
			continue;
		}
		if (m->price < 0) m->price = 0;
		if (!Company::IsValidID(m->offer_buyer) || m->offer_buyer == m->seller) {
			m->offer_buyer = CompanyID::Invalid();
			m->offer_price = 0;
		} else if (m->offer_price < 0) {
			m->offer_price = 0;
		}
	}
}

static void Save_R3MK()
{
	SaveLoadTableData slt = SlTableHeader(_market_listing_desc);

	for (const MarketListing *m : MarketListing::Iterate()) {
		/* Never write a dangling listing into a savegame: the vehicle may have
		 * been sold or deleted while the listing was still alive. */
		if (!R3RMarketListingDisplayable(m)) continue;
		SlSetArrayIndex(m->index.base());
		SlObjectSaveFiltered(const_cast<MarketListing *>(m), slt);
	}
}

extern const ChunkHandler second_hand_market_chunk_handlers[] = {
	{ 'R3MK', Save_R3MK, Load_R3MK, nullptr, nullptr, ChunkType::Table }, // R3R second-hand market listings
};

extern const ChunkHandlerTable _second_hand_market_chunk_handlers(second_hand_market_chunk_handlers);
