/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file station_widget.h Types related to the station widgets. */

#ifndef WIDGETS_STATION_WIDGET_H
#define WIDGETS_STATION_WIDGET_H

/** Widgets of the #StationViewWindow class. */
enum StationViewWidgets : WidgetID {
	WID_SV_CAPTION,            ///< Caption of the window.
	WID_SV_GROUP,              ///< label for "group by"
	WID_SV_GROUP_BY,           ///< 'Group by' button
	WID_SV_SORT_ORDER,         ///< 'Sort order' button
	WID_SV_SORT_BY,            ///< 'Sort by' button
	WID_SV_WAITING,            ///< List of waiting cargo.
	WID_SV_SCROLLBAR,          ///< Scrollbar.
	WID_SV_ACCEPT_RATING_LIST, ///< List of accepted cargoes / rating of cargoes.
	WID_SV_LOCATION,           ///< 'Location' button.
	WID_SV_ACCEPTS_RATINGS,    ///< 'Accepts' / 'Ratings' button.
	WID_SV_RENAME,             ///< 'Rename' button.
	WID_SV_CLOSE_AIRPORT,      ///< 'Close airport' button.
	WID_SV_CLOSE_AIRPORT_SEL,  ///< Container for 'close airport' button, which can be hidden.
	WID_SV_TRAINS,             ///< List of scheduled trains button.
	WID_SV_ROADVEHS,           ///< List of scheduled road vehs button.
	WID_SV_SHIPS,              ///< List of scheduled ships button.
	WID_SV_PLANES,             ///< List of scheduled planes button.
	WID_SV_CATCHMENT,          ///< Toggle catchment area highlight.
	WID_SV_DEPARTURES,         ///< Departures button.
	WID_SV_HISTORY,            ///< Cargo history button.
	WID_SV_R3R_YARDS,          ///< R3R: open the station yard management window.
};

/** Widgets of the #StationYardWindow class (R3R station yard management). */
enum StationYardWidgets : WidgetID {
	WID_SY_CAPTION,      ///< Caption of the window.
	WID_SY_LIST,         ///< List of platforms.
	WID_SY_SCROLLBAR,    ///< Scrollbar of the platform list.
	WID_SY_YARD_SEL,     ///< R3R: select which yard the buttons below apply to (0 = no yard / whole station).
	WID_SY_ASSIGN,       ///< R3R: assign the selected platform to the selected yard.
	WID_SY_NEW_YARD,     ///< R3R: create a new yard and select it.
	WID_SY_SHARED_SEL,   ///< R3R: choose the shared fallback yard of the selected yard (0 = none).
	WID_SY_WORKSHOP,     ///< R3R: toggle whether the selected yard is a workshop (servicing yard).
	WID_SY_LOCATE,       ///< Scroll the main view to the selected platform.
	WID_SY_RENAME,       ///< R3R: give the selected yard a name of its own.
	WID_SY_DELETE,       ///< R3R: delete the selected yard.
	WID_SY_DISPATCH,     ///< R3R: open the dispatch pool window of the selected yard (KI-586).
};

/** Widgets of the #StationDispatchWindow class (R3R dispatch pool management). */
enum StationDispatchWidgets : WidgetID {
	WID_SD_CAPTION,      ///< Caption of the window.
	WID_SD_YARD_SEL,     ///< R3R: choose which yard's pool is shown.
	WID_SD_LIST,         ///< List of pool entries.
	WID_SD_SCROLLBAR,    ///< Scrollbar of the list.
	WID_SD_ADD,          ///< Add the order list of a train as a pool entry.
	WID_SD_DELETE,       ///< Remove the selected pool entry.
	WID_SD_SLOTS_DOWN,   ///< Decrease the slots of the selected entry.
	WID_SD_SLOTS_UP,     ///< Increase the slots of the selected entry.
	WID_SD_RULE,         ///< R3R (round 451): open the allocation rule program editor of this yard.
	WID_SD_ASSIGNED_USERS, ///< R3R (round 653): list the segments assigned this schedule from this yard.
};

/** Widgets of the #DispatchProgramWindow class (R3R dispatch allocation rule program). */
enum DispatchProgramWidgets : WidgetID {
	WID_DP_CAPTION,      ///< Caption of the window.
	WID_DP_LIST,         ///< The instruction list (drawn by hand, one line per instruction).
	WID_DP_SCROLLBAR,    ///< Scrollbar of the instruction list.
	WID_DP_INSERT,       ///< Insert a new instruction (if / or / else / endif / allow / deny).
	WID_DP_DELETE,       ///< Delete the selected instruction.
	WID_DP_CLEAR,        ///< Clear the whole program.
	WID_DP_VAR,          ///< Condition variable of the selected if/else-if line.
	WID_DP_OP,           ///< Toggle the comparison between >= and <=.
	WID_DP_VALUE_DOWN,   ///< Decrease the threshold.
	WID_DP_VALUE,        ///< Display the threshold.
	WID_DP_VALUE_UP,     ///< Increase the threshold.
	WID_DP_RESULT_KIND,  ///< Toggle the selected result between allow and deny.
	WID_DP_SCHEDULE,     ///< Choose which dispatch schedule the selected result refers to.
	WID_DP_RESIZE,       ///< Resize handle.
};

/** Widgets of the #CompanyStationsWindow class. */
enum StationListWidgets : WidgetID {
	/* Name starts with ST instead of S, because of collision with SaveLoadWidgets */
	WID_STL_CAPTION,        ///< Caption of the window.
	WID_STL_LIST,           ///< The main panel, list of stations.
	WID_STL_SCROLLBAR,      ///< Scrollbar next to the main panel.

	/* Vehicletypes need to be in order of StationFacility due to bit magic */
	WID_STL_TRAIN,          ///< 'TRAIN' button - list only facilities where is a railroad station.
	WID_STL_TRUCK,          ///< 'TRUCK' button - list only facilities where is a truck stop.
	WID_STL_BUS,            ///< 'BUS' button - list only facilities where is a bus stop.
	WID_STL_AIRPLANE,       ///< 'AIRPLANE' button - list only facilities where is an airport.
	WID_STL_SHIP,           ///< 'SHIP' button - list only facilities where is a dock.
	WID_STL_FACILALL,       ///< 'ALL' button - list all facilities.

	WID_STL_SORTBY,         ///< 'Sort by' button - reverse sort direction.
	WID_STL_SORTDROPBTN,    ///< Dropdown button.
	WID_STL_FILTER,         ///< Filter of name.

	WID_STL_CARGODROPDOWN,  ///< Cargo type dropdown list.
};

/** Widgets of the #SelectStationWindow class. */
enum JoinStationWidgets : WidgetID {
	WID_JS_CAPTION, ///< Caption of the window.
	WID_JS_PANEL, ///< Main panel.
	WID_JS_SCROLLBAR, ///< Scrollbar of the panel.
};

#endif /* WIDGETS_STATION_WIDGET_H */
