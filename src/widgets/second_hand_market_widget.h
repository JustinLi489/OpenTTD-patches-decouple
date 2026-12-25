/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file second_hand_market_widget.h Widgets of the R3R second-hand market window. */

#ifndef WIDGETS_SECOND_HAND_MARKET_WIDGET_H
#define WIDGETS_SECOND_HAND_MARKET_WIDGET_H

/** Widgets of the #SecondHandMarketWindow class. */
enum SecondHandMarketWidgets : WidgetID {
	WID_MKT_CAPTION,             ///< Caption of the window.
	WID_MKT_LIST_TITLE,          ///< Title of the listing list.
	WID_MKT_MARKET_LIST,         ///< List of all vehicles offered for sale.
	WID_MKT_MARKET_SCROLLBAR,    ///< Scrollbar of the market list.
	WID_MKT_BUY,                 ///< Buy the selected listing.
	WID_MKT_OFFER,               ///< Make an offer on the selected listing.
	WID_MKT_SET_PRICE,           ///< Change the asking price of our own listing.
	WID_MKT_WITHDRAW,            ///< Withdraw our own listing.
	WID_MKT_ACCEPT_OFFER,        ///< Accept the pending offer of our own listing.
	WID_MKT_REJECT_OFFER,        ///< Reject the pending offer of our own listing.
	WID_MKT_OWN_TITLE,           ///< Title of our stopped vehicles list.
	WID_MKT_OWN_LIST,            ///< List of our stopped vehicles which can be listed.
	WID_MKT_OWN_SCROLLBAR,       ///< Scrollbar of the own vehicle list.
	WID_MKT_LIST_VEHICLE,        ///< Put the selected own vehicle up for sale.
};

#endif /* WIDGETS_SECOND_HAND_MARKET_WIDGET_H */
