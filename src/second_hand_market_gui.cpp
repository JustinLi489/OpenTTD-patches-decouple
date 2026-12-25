/*
 * This file is part of OpenTTD.
 * OpenTTD is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, version 2.
 * OpenTTD is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 * See the GNU General Public License for more details. You should have received a copy of the GNU General Public License along with OpenTTD. If not, see <https://www.gnu.org/licenses/old-licenses/gpl-2.0>.
 */

/** @file second_hand_market_gui.cpp R3R (round 644): the second-hand market window. */

#include "stdafx.h"
#include "second_hand_market_gui.h"
#include "second_hand_market.h"
#include "second_hand_market_cmd.h"

#include "command_func.h"
#include "company_base.h"
#include "company_func.h"
#include "core/string_consumer.hpp"
#include "currency_func.h"
#include "error.h"
#include "gfx_func.h"
#include "gui.h"
#include "palette_func.h"
#include "textbuf_gui.h"
#include "train.h"
#include "strings_func.h"
#include "vehicle_base.h"
#include "vehicle_gui.h"
#include "window_func.h"
#include "window_gui.h"
#include "zoom_func.h"

#include "widgets/second_hand_market_widget.h"

#include <algorithm>
#include <vector>

#include "table/strings.h"

#include "safeguards.h"

/** Row height shared by the two vehicle lists (the taller of two text lines and the largest vehicle image). */
static int R3RMarketRowHeight()
{
	const int image_height = ScaleGUITrad(24);
	const int text_height = static_cast<int>(GetCharacterHeight(FontSize::Normal) + GetCharacterHeight(FontSize::Small));
	return std::max(image_height, text_height) + 2;
}

static constexpr NWidgetPart _nested_second_hand_market_widgets[] = {
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_CLOSEBOX, Colours::Grey),
		NWidget(WWT_CAPTION, Colours::Grey, WID_MKT_CAPTION), SetStringTip(STR_R3R_MARKET_CAPTION, STR_TOOLTIP_WINDOW_TITLE_DRAG_THIS),
		NWidget(WWT_SHADEBOX, Colours::Grey),
		NWidget(WWT_DEFSIZEBOX, Colours::Grey),
		NWidget(WWT_STICKYBOX, Colours::Grey),
	EndContainer(),

	/* Title labels live inside a WWT_PANEL with SetFill(1, 1): a bare WWT_TEXT /
	 * WWT_LABEL has no background of its own and left an unpainted strip ("镂空"). */
	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(WWT_LABEL, Colours::Invalid, WID_MKT_LIST_TITLE), SetFill(1, 1), SetMinimalTextLines(1, WidgetDimensions::unscaled.framerect.Vertical()), SetResize(1, 0), SetStringTip(STR_R3R_MARKET_LIST_TITLE),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_MKT_MARKET_LIST), SetMinimalSize(520, 120), SetResize(1, 10), SetToolTip(STR_R3R_MARKET_LIST_TOOLTIP), SetScrollbar(WID_MKT_MARKET_SCROLLBAR), EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_MKT_MARKET_SCROLLBAR),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MKT_BUY), SetMinimalSize(80, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_MARKET_BUY, STR_R3R_MARKET_BUY_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MKT_OFFER), SetMinimalSize(80, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_MARKET_OFFER, STR_R3R_MARKET_OFFER_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MKT_SET_PRICE), SetMinimalSize(80, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_MARKET_SET_PRICE, STR_R3R_MARKET_SET_PRICE_TOOLTIP),
		EndContainer(),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(NWID_HORIZONTAL, NWidContainerFlag::EqualSize),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MKT_WITHDRAW), SetMinimalSize(80, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_MARKET_WITHDRAW, STR_R3R_MARKET_WITHDRAW_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MKT_ACCEPT_OFFER), SetMinimalSize(80, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_MARKET_ACCEPT_OFFER, STR_R3R_MARKET_ACCEPT_OFFER_TOOLTIP),
			NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MKT_REJECT_OFFER), SetMinimalSize(80, 12), SetResize(1, 0), SetFill(1, 0), SetStringTip(STR_R3R_MARKET_REJECT_OFFER, STR_R3R_MARKET_REJECT_OFFER_TOOLTIP),
		EndContainer(),
	EndContainer(),

	NWidget(WWT_PANEL, Colours::Grey),
		NWidget(WWT_LABEL, Colours::Invalid, WID_MKT_OWN_TITLE), SetFill(1, 1), SetMinimalTextLines(1, WidgetDimensions::unscaled.framerect.Vertical()), SetResize(1, 0), SetStringTip(STR_R3R_MARKET_OWN_TITLE),
	EndContainer(),
	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PANEL, Colours::Grey, WID_MKT_OWN_LIST), SetMinimalSize(520, 90), SetResize(1, 10), SetToolTip(STR_R3R_MARKET_OWN_TOOLTIP), SetScrollbar(WID_MKT_OWN_SCROLLBAR), EndContainer(),
		NWidget(NWID_VSCROLLBAR, Colours::Grey, WID_MKT_OWN_SCROLLBAR),
	EndContainer(),

	NWidget(NWID_HORIZONTAL),
		NWidget(WWT_PUSHTXTBTN, Colours::Grey, WID_MKT_LIST_VEHICLE), SetMinimalSize(140, 12), SetStringTip(STR_R3R_MARKET_LIST_VEHICLE, STR_R3R_MARKET_LIST_VEHICLE_TOOLTIP),
		NWidget(WWT_PANEL, Colours::Grey), SetMinimalSize(0, 0), SetResize(1, 0), SetFill(1, 0), EndContainer(),
		NWidget(WWT_RESIZEBOX, Colours::Grey),
	EndContainer(),
};

/** The second-hand market window. One instance per player. */
struct SecondHandMarketWindow : Window {
private:
	enum class QueryAction : uint8_t {
		None,
		ListVehicle,
		SetPrice,
		Offer,
	};

	Scrollbar *market_scroll = nullptr;   ///< Scrollbar of the market listing list.
	Scrollbar *own_scroll = nullptr;      ///< Scrollbar of our stopped vehicles list.
	std::vector<MarketListingID> listing_rows; ///< Displayable market listings.
	std::vector<VehicleID> vehicle_rows;       ///< Our stopped chains which may be listed.
	MarketListingID selected_listing = INVALID_MARKET_LISTING; ///< Selected market listing.
	VehicleID selected_vehicle = VehicleID::Invalid();         ///< Selected own vehicle.
	QueryAction query_action = QueryAction::None;              ///< What the open query window is for.
	VehicleID query_vehicle = VehicleID::Invalid();            ///< Vehicle captured for the query.
	MarketListingID query_listing = INVALID_MARKET_LISTING;    ///< Listing captured for the query.

	/** Rebuild both lists and validate the selections. */
	void Rebuild()
	{
		this->listing_rows.clear();
		for (MarketListing *m : MarketListing::Iterate()) {
			if (R3RMarketListingDisplayable(m)) this->listing_rows.push_back(m->index);
		}
		std::sort(this->listing_rows.begin(), this->listing_rows.end());

		this->vehicle_rows.clear();
		if (Company::IsValidID(_local_company)) {
			for (Vehicle *v : Vehicle::Iterate()) {
				if (!R3RMarketVehicleCanList(v, _local_company)) continue;
				bool listed = false;
				for (const MarketListing *m : MarketListing::Iterate()) {
					if (m->seller == _local_company && m->vehicle == v->index) {
						listed = true;
						break;
					}
				}
				if (!listed) this->vehicle_rows.push_back(v->index);
			}
			std::sort(this->vehicle_rows.begin(), this->vehicle_rows.end());
		}

		if (this->selected_listing != INVALID_MARKET_LISTING &&
				std::find(this->listing_rows.begin(), this->listing_rows.end(), this->selected_listing) == this->listing_rows.end()) {
			this->selected_listing = INVALID_MARKET_LISTING;
		}
		if (this->selected_vehicle != VehicleID::Invalid() &&
				std::find(this->vehicle_rows.begin(), this->vehicle_rows.end(), this->selected_vehicle) == this->vehicle_rows.end()) {
			this->selected_vehicle = VehicleID::Invalid();
		}

		this->market_scroll->SetCount(static_cast<int>(this->listing_rows.size()));
		this->own_scroll->SetCount(static_cast<int>(this->vehicle_rows.size()));
	}

	/** Draw one row with the vehicle image, the name and two text lines. */
	void DrawVehicleRow(const Rect &row, const Vehicle *v, const std::string &line1, const std::string &line2, TextColour line2_colour, bool selected) const
	{
		const bool rtl = _current_text_dir == TD_RTL;
		const int step = row.Height();
		if (selected) GfxFillRect(row.left - 1, row.top, row.right + 1, row.bottom, PC_DARK_GREY);

		const int image_height = ScaleGUITrad(GetVehicleHeight(v->type));
		const int thumb_limit = std::max(0, row.Width() * 2 / 5);
		const int thumb_width = std::min(GetVehicleWidth(v, EngineImageType::InList), thumb_limit);
		const Rect thumb = row.WithWidth(thumb_width, rtl).WithHeight(image_height, false).Translate(0, (step - image_height) / 2);
		DrawVehicleImage(v, thumb, VehicleID::Invalid(), EngineImageType::InList, 0);

		const Rect tr = row.Indent(thumb_width + WidgetDimensions::scaled.hsep_normal, rtl);
		DrawString(tr.left, tr.right, row.top + 1, line1, TextColour::White);
		DrawString(tr.left, tr.right, row.top + 1 + GetCharacterHeight(FontSize::Normal), line2, line2_colour, AlignmentH::Start, false, FontSize::Small);
	}

	void DrawMarketList(const Rect &r) const
	{
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		if (this->listing_rows.empty()) {
			DrawString(ir.left, ir.right, ir.top, STR_R3R_MARKET_LIST_EMPTY);
			return;
		}
		const NWidgetBase *const list_widget = this->GetWidget<NWidgetBase>(WID_MKT_MARKET_LIST);
		const int step = (list_widget != nullptr && list_widget->resize_y > 0) ? static_cast<int>(list_widget->resize_y) : R3RMarketRowHeight();

		for (int i = this->market_scroll->GetPosition(), y = ir.top;
				i < static_cast<int>(this->listing_rows.size()) && this->market_scroll->IsVisible(i); i++, y += step) {
			const MarketListing *const m = MarketListing::GetIfValid(this->listing_rows[i]);
			if (m == nullptr) continue;
			const Vehicle *const v = Vehicle::GetIfValid(m->vehicle);
			if (v == nullptr) continue;

			const Rect row = ir.WithY(y, y + step - 1);
			int left = row.left;
			const Colours colour = Company::IsValidID(m->seller) ? Company::Get(m->seller)->colour : Colours::Grey;
			GfxFillRect(left, y + 2, left + 3, y + step - 3, GetColourGradient(colour, Shade::Dark));
			left += 7;
			const Rect content = row.WithX(left, row.right);

			const std::string name = GetString(STR_VEHICLE_NAME, v->index.base());
			const std::string company = Company::IsValidID(m->seller) ? GetString(STR_COMPANY_NAME, m->seller) : std::string();
			const std::string line1 = GetString(STR_R3R_MARKET_ROW_NAME, name, company);
			std::string line2 = GetString(STR_R3R_MARKET_ROW_PRICE, GetString(STR_JUST_CURRENCY_LONG, m->price));
			TextColour line2_colour = TextColour::Silver;
			if (Company::IsValidID(m->offer_buyer) && m->offer_buyer != m->seller) {
				line2 += "  ";
				line2 += GetString(STR_R3R_MARKET_ROW_OFFER, GetString(STR_COMPANY_NAME, m->offer_buyer), GetString(STR_JUST_CURRENCY_LONG, m->offer_price));
				line2_colour = TextColour::Orange;
			}
			this->DrawVehicleRow(content, v, line1, line2, line2_colour, this->selected_listing == m->index);
		}
	}

	void DrawOwnList(const Rect &r) const
	{
		const Rect ir = r.Shrink(WidgetDimensions::scaled.framerect);
		if (this->vehicle_rows.empty()) {
			DrawString(ir.left, ir.right, ir.top, STR_R3R_MARKET_OWN_EMPTY);
			return;
		}
		const NWidgetBase *const list_widget = this->GetWidget<NWidgetBase>(WID_MKT_OWN_LIST);
		const int step = (list_widget != nullptr && list_widget->resize_y > 0) ? static_cast<int>(list_widget->resize_y) : R3RMarketRowHeight();

		for (int i = this->own_scroll->GetPosition(), y = ir.top;
				i < static_cast<int>(this->vehicle_rows.size()) && this->own_scroll->IsVisible(i); i++, y += step) {
			const Vehicle *const v = Vehicle::GetIfValid(this->vehicle_rows[i]);
			if (v == nullptr) continue;

			const Rect row = ir.WithY(y, y + step - 1);
			const std::string name = GetString(STR_VEHICLE_NAME, v->index.base());
			const std::string line2 = GetString(STR_R3R_MARKET_OWN_ROW, GetString(STR_JUST_CURRENCY_LONG, R3RMarketScrapValue(v)));
			this->DrawVehicleRow(row, v, name, line2, TextColour::Silver, this->selected_vehicle == v->index);
		}
	}

	MarketListing *GetSelectedListing() const
	{
		if (this->selected_listing == INVALID_MARKET_LISTING) return nullptr;
		return MarketListing::GetIfValid(this->selected_listing);
	}

	Vehicle *GetSelectedVehicle() const
	{
		return Vehicle::GetIfValid(this->selected_vehicle);
	}

	/** Open the price query for \a action, prefilled with \a current (in the display currency). */
	void OpenPriceQuery(QueryAction action, StringID caption, Money current)
	{
		this->query_action = action;
		const int64_t display = (current * GetCurrency().rate).base();
		ShowQueryString(GetString(STR_JUST_INT, display), caption, 20, this, CS_NUMERAL, QueryStringFlag::AcceptUnchanged);
	}

public:
	SecondHandMarketWindow(WindowDesc &desc) : Window(desc)
	{
		this->CreateNestedTree();
		this->market_scroll = this->GetScrollbar(WID_MKT_MARKET_SCROLLBAR);
		this->own_scroll = this->GetScrollbar(WID_MKT_OWN_SCROLLBAR);
		this->FinishInitNested(0);
	}

	void OnInit() override
	{
		this->owner = _local_company;
		this->Rebuild();
	}

	void UpdateWidgetSize(WidgetID widget, Dimension &size, const Dimension &padding, Dimension &fill, Dimension &resize) override
	{
		if (widget == WID_MKT_MARKET_LIST || widget == WID_MKT_OWN_LIST) {
			resize.height = R3RMarketRowHeight();
			size.height = resize.height * 6 + WidgetDimensions::scaled.framerect.Vertical();
		}
	}

	void DrawWidget(const Rect &r, WidgetID widget) const override
	{
		if (widget == WID_MKT_MARKET_LIST) {
			this->DrawMarketList(r);
		} else if (widget == WID_MKT_OWN_LIST) {
			this->DrawOwnList(r);
		}
	}

	void OnResize() override
	{
		this->market_scroll->SetCapacityFromWidget(this, WID_MKT_MARKET_LIST, WidgetDimensions::scaled.framerect.Vertical());
		this->own_scroll->SetCapacityFromWidget(this, WID_MKT_OWN_LIST, WidgetDimensions::scaled.framerect.Vertical());
	}

	void OnPaint() override
	{
		this->Rebuild();

		const bool can_act = Company::IsValidID(_local_company);
		const MarketListing *const m = this->GetSelectedListing();
		const bool own_sel = m != nullptr && m->seller == _local_company;
		const bool other_sel = m != nullptr && m->seller != _local_company;
		const bool has_offer = own_sel && Company::IsValidID(m->offer_buyer) && m->offer_buyer != m->seller;
		const bool buyable = other_sel && R3RMarketListingIsBuyable(m, _local_company);
		const Vehicle *const v = this->GetSelectedVehicle();
		const bool can_list = v != nullptr && R3RMarketVehicleCanList(v, _local_company);

		this->SetWidgetDisabledState(WID_MKT_BUY, !can_act || !buyable);
		this->SetWidgetDisabledState(WID_MKT_OFFER, !can_act || !buyable);
		this->SetWidgetDisabledState(WID_MKT_SET_PRICE, !can_act || !own_sel);
		this->SetWidgetDisabledState(WID_MKT_WITHDRAW, !can_act || !own_sel);
		this->SetWidgetDisabledState(WID_MKT_ACCEPT_OFFER, !can_act || !has_offer);
		this->SetWidgetDisabledState(WID_MKT_REJECT_OFFER, !can_act || !has_offer);
		this->SetWidgetDisabledState(WID_MKT_LIST_VEHICLE, !can_act || !can_list);

		this->DrawWidgets();
	}

	void OnInvalidateData(int data = 0, bool gui_scope = true) override
	{
		if (!gui_scope) return;
		this->Rebuild();
		this->SetDirty();
	}

	void OnClick(Point pt, WidgetID widget, int click_count) override
	{
		switch (widget) {
			case WID_MKT_MARKET_LIST: {
				const size_t sel = this->market_scroll->GetScrolledRowFromWidget(pt.y, this, WID_MKT_MARKET_LIST, WidgetDimensions::scaled.framerect.top);
				if (sel == Scrollbar::npos || sel >= this->listing_rows.size()) return;
				this->selected_listing = this->listing_rows[sel];
				this->SetDirty();
				break;
			}

			case WID_MKT_OWN_LIST: {
				const size_t sel = this->own_scroll->GetScrolledRowFromWidget(pt.y, this, WID_MKT_OWN_LIST, WidgetDimensions::scaled.framerect.top);
				if (sel == Scrollbar::npos || sel >= this->vehicle_rows.size()) return;
				this->selected_vehicle = this->vehicle_rows[sel];
				this->SetDirty();
				break;
			}

			case WID_MKT_BUY: {
				const MarketListing *const m = this->GetSelectedListing();
				if (m == nullptr || m->seller == _local_company) break;
				Command<Commands::R3RMarketBuy>::Post(STR_ERROR_R3R_MARKET_BUY_FAILED, m->index.base());
				break;
			}

			case WID_MKT_OFFER: {
				const MarketListing *const m = this->GetSelectedListing();
				if (m == nullptr || m->seller == _local_company) break;
				this->query_listing = m->index;
				this->OpenPriceQuery(QueryAction::Offer, STR_R3R_MARKET_QUERY_OFFER_TITLE, m->price);
				break;
			}

			case WID_MKT_SET_PRICE: {
				const MarketListing *const m = this->GetSelectedListing();
				if (m == nullptr || m->seller != _local_company) break;
				this->query_listing = m->index;
				this->OpenPriceQuery(QueryAction::SetPrice, STR_R3R_MARKET_QUERY_PRICE_TITLE, m->price);
				break;
			}

			case WID_MKT_WITHDRAW: {
				const MarketListing *const m = this->GetSelectedListing();
				if (m == nullptr || m->seller != _local_company) break;
				Command<Commands::R3RMarketWithdraw>::Post(STR_ERROR_R3R_MARKET_NOT_YOURS, m->index.base());
				break;
			}

			case WID_MKT_ACCEPT_OFFER: {
				const MarketListing *const m = this->GetSelectedListing();
				if (m == nullptr || m->seller != _local_company) break;
				Command<Commands::R3RMarketRespondOffer>::Post(STR_ERROR_R3R_MARKET_NO_OFFER, m->index.base(), true);
				break;
			}

			case WID_MKT_REJECT_OFFER: {
				const MarketListing *const m = this->GetSelectedListing();
				if (m == nullptr || m->seller != _local_company) break;
				Command<Commands::R3RMarketRespondOffer>::Post(STR_ERROR_R3R_MARKET_NO_OFFER, m->index.base(), false);
				break;
			}

			case WID_MKT_LIST_VEHICLE: {
				const Vehicle *const v = this->GetSelectedVehicle();
				if (v == nullptr || !R3RMarketVehicleCanList(v, _local_company)) break;
				this->query_vehicle = v->index;
				this->OpenPriceQuery(QueryAction::ListVehicle, STR_R3R_MARKET_QUERY_LIST_TITLE, R3RMarketScrapValue(v));
				break;
			}

			default:
				break;
		}
	}

	void OnQueryTextFinished(std::optional<std::string> str) override
	{
		const QueryAction action = this->query_action;
		this->query_action = QueryAction::None;
		const VehicleID qv = this->query_vehicle;
		const MarketListingID ql = this->query_listing;
		this->query_vehicle = VehicleID::Invalid();
		this->query_listing = INVALID_MARKET_LISTING;

		if (action == QueryAction::None || !str.has_value() || str->empty()) return;
		const auto llvalue = ParseInteger<int64_t>(*str, 10, true);
		if (!llvalue.has_value() || *llvalue < 0) {
			ShowErrorMessage(GetEncodedString(STR_ERROR_R3R_MARKET_INVALID_PRICE), {}, WarningLevel::Info);
			return;
		}
		const Money price = static_cast<int64_t>(*llvalue / static_cast<int64_t>(GetCurrency().rate));

		switch (action) {
			case QueryAction::ListVehicle:
				if (qv != VehicleID::Invalid()) {
					Command<Commands::R3RMarketList>::Post(STR_ERROR_CAN_T_DO_THIS, qv.base(), price);
				}
				break;
			case QueryAction::SetPrice:
				if (ql != INVALID_MARKET_LISTING) {
					Command<Commands::R3RMarketSetPrice>::Post(STR_ERROR_CAN_T_DO_THIS, ql.base(), price);
				}
				break;
			case QueryAction::Offer:
				if (ql != INVALID_MARKET_LISTING) {
					Command<Commands::R3RMarketOffer>::Post(STR_ERROR_CAN_T_DO_THIS, ql.base(), price);
				}
				break;
			default:
				break;
		}
		this->SetDirty();
	}
};

static WindowDesc _second_hand_market_desc(__FILE__, __LINE__,
	WindowPosition::Automatic, "r3r_second_hand_market", 540, 360,
	WindowClass::R3RSecondHandMarket, WindowClass::None,
	WindowDefaultFlag::Construction,
	_nested_second_hand_market_widgets
);

void ShowR3RSecondHandMarketWindow()
{
	if (BringWindowToFrontById(WindowClass::R3RSecondHandMarket, 0) != nullptr) return;
	new SecondHandMarketWindow(_second_hand_market_desc);
}
