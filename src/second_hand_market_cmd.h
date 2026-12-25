/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file second_hand_market_cmd.h R3R (round 644): second-hand market commands. */

#ifndef SECOND_HAND_MARKET_CMD_H
#define SECOND_HAND_MARKET_CMD_H

#include "command_type.h"
#include "money_type.h"

DEF_CMD_TUPLE_NT (Commands::R3RMarketList,         CmdR3RMarketList,         {}, CommandType::OtherManagement, CmdDataT<uint32_t, Money>)
DEF_CMD_TUPLE_NT (Commands::R3RMarketWithdraw,     CmdR3RMarketWithdraw,     {}, CommandType::OtherManagement, CmdDataT<uint32_t>)
DEF_CMD_TUPLE_NT (Commands::R3RMarketSetPrice,     CmdR3RMarketSetPrice,     {}, CommandType::OtherManagement, CmdDataT<uint32_t, Money>)
DEF_CMD_TUPLE_NT (Commands::R3RMarketOffer,        CmdR3RMarketOffer,        {}, CommandType::OtherManagement, CmdDataT<uint32_t, Money>)
DEF_CMD_TUPLE_NT (Commands::R3RMarketRespondOffer, CmdR3RMarketRespondOffer, {}, CommandType::OtherManagement, CmdDataT<uint32_t, bool>)
DEF_CMD_TUPLE_NT (Commands::R3RMarketBuy,          CmdR3RMarketBuy,          {}, CommandType::OtherManagement, CmdDataT<uint32_t>)

#endif /* SECOND_HAND_MARKET_CMD_H */
