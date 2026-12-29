/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file r3r_schedule_gui.h R3R: the schedule pool (排程池) management window. */

#ifndef R3R_SCHEDULE_GUI_H
#define R3R_SCHEDULE_GUI_H

#include "company_type.h"
#include "order_type.h"
#include "station_type.h"
#include "vehicle_type.h"

/** R3R (第 653 轮, 需求3): the two user lists of a schedule. */
enum class R3RScheduleUsersMode : uint8_t {
	Own,      ///< 自用：自有排程 == 该排程的段。
	Assigned, ///< 分配得：调度池分配得该排程的段（不含耦合借用）。
};

struct OrderList;

/** R3R (第 419 轮): 排程的显示名（自定义名优先、否则首车名/无名排程）。 */
std::string R3RScheduleLabelOf(const OrderList *ol);

/** R3R (第 653 轮, 需求3): 打开给定排程的编辑窗口（有主→首车订单窗口；无主→无主排程编辑器）。 */
void R3RShowScheduleEditorFor(const OrderList *ol);

/**
 * R3R (第 653 轮, 需求3): open the segment list of a schedule.
 * @param schedule  排程（OrderList 池下标）。
 * @param mode      Own = 自有排程为它的段；Assigned = 分配得它的段（不含耦合借用）。
 * @param station   非 Invalid 时只列从该车站领取的段（Q3-8 B），并与 \a yard 一起过滤。
 * @param yard      领取场（0 = 整站）。
 */
void ShowR3RScheduleUsersWindow(OrderListID schedule, R3RScheduleUsersMode mode,
		StationID station = StationID::Invalid(), uint16_t yard = 0);

/**
 * R3R (第 417 轮): open (or bring to the front) the schedule pool window of \a company.
 * @param company The company whose schedules are managed.
 * @param target  The vehicle the "assign" button initially applies to, or an invalid id.
 */
void ShowR3RScheduleWindow(CompanyID company, VehicleID target);

/** R3R (第 654 轮): 为列车打开「选择指定排程」窗口（控制段分配排程，可选本公司/
 *  无主排程以及别家公司公开排程）。 */
void ShowR3RScheduleAssignToTrainWindow(CompanyID company, VehicleID veh);

struct OrderList;

/**
 * R3R (第 421 轮, C-8 / E-2): open the order editor of an ownerless (loose) schedule.
 *
 * A loose schedule has no vehicle, so the normal VehicleOrders window cannot be used:
 * it is keyed on a VehicleID and its buttons post vehicle commands. This window edits
 * the order list directly through the dedicated R3R commands.
 *
 * @param ol The ownerless schedule to edit; must not be nullptr.
 */
void ShowR3RScheduleEditor(OrderList *ol);

/**
 * R3R (round 610): open the small chooser window which leads to the global previews
 * of all companies' couple groups and schedules.
 */
void ShowR3RGlobalPreviewWindow();

/**
 * R3R (round 610): open the read-only preview of every company's schedules.
 * Every row carries a company colour block in front of the schedule name.
 */
void ShowR3RScheduleGlobalWindow();

#endif /* R3R_SCHEDULE_GUI_H */
