/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A small built-in operator table (see plmn_names.h). Names are shown as a lookup aid only; the broadcast PLMN is
 * always printed next to them. */
#include <stddef.h>

#include "plmn_names.h"

struct plmn_name {
	unsigned short mcc, mnc;
	unsigned char digits;
	const char *name;
};

/* Generated from public ITU/GSMA/operator listings; add entries freely, largest MCC/MNC first is not required. */
static const struct plmn_name operators[] = {
	/* Turkey */
	{286, 1, 2, "Turkcell"},
	{286, 2, 2, "Vodafone TR"},
	{286, 3, 2, "Türk Telekom"},
	{286, 4, 2, "Turkcell"},
	/* United Kingdom */
	{234, 15, 2, "Vodafone UK"},
	{234, 10, 2, "O2 UK"},
	{234, 30, 2, "EE"},
	{234, 20, 2, "Three UK"},
	{234, 33, 2, "EE"},
	{234, 05, 2, "Vodafone UK"},
	/* Germany */
	{262, 1, 2, "Telekom"},
	{262, 2, 2, "Vodafone DE"},
	{262, 3, 2, "O2 DE"},
	{262, 7, 2, "O2 DE"},
	{262, 8, 2, "Telekom"},
	/* United States (310/311: mostly 3-digit MNCs) */
	{310, 260, 3, "T-Mobile US"},
	{310, 410, 3, "AT&T"},
	{310, 12, 3, "Verizon"},
	{310, 120, 3, "Sprint"},
	{310, 150, 3, "AT&T"},
	{310, 160, 3, "T-Mobile US"},
	{310, 170, 3, "AT&T"},
	{310, 200, 3, "T-Mobile US"},
	{310, 210, 3, "T-Mobile US"},
	{310, 230, 3, "C Spire"},
	{310, 240, 3, "T-Mobile US"},
	{310, 250, 3, "T-Mobile US"},
	{310, 270, 3, "T-Mobile US"},
	{310, 310, 3, "T-Mobile US"},
	{310, 490, 3, "T-Mobile US"},
	{310, 560, 3, "AT&T"},
	{311, 480, 3, "Verizon"},
	{311, 481, 3, "Verizon"},
	{311, 490, 3, "T-Mobile US"},
	{311, 580, 3, "US Cellular"},
	/* Canada */
	{302, 220, 3, "Telus"},
	{302, 610, 3, "Bell"},
	{302, 720, 3, "Rogers"},
	/* France */
	{208, 1, 2, "Orange FR"},
	{208, 10, 2, "SFR"},
	{208, 15, 2, "Free Mobile"},
	{208, 20, 2, "Bouygues Telecom"},
	/* Spain */
	{214, 1, 2, "Vodafone ES"},
	{214, 3, 2, "Orange ES"},
	{214, 7, 2, "Movistar"},
	/* Italy */
	{222, 1, 2, "TIM"},
	{222, 10, 2, "Vodafone IT"},
	{222, 88, 2, "Wind Tre"},
	{222, 99, 2, "Wind Tre"},
	/* Netherlands */
	{204, 4, 2, "Vodafone NL"},
	{204, 8, 2, "KPN"},
	{204, 12, 2, "T-Mobile NL"},
	{204, 16, 2, "T-Mobile NL"},
	{204, 20, 2, "T-Mobile NL"},
	/* Belgium */
	{206, 1, 2, "Proximus"},
	{206, 10, 2, "Orange BE"},
	{206, 20, 2, "Telenet"},
	/* Switzerland */
	{228, 1, 2, "Swisscom"},
	{228, 2, 2, "Sunrise"},
	{228, 3, 2, "Salt"},
	/* Austria */
	{232, 1, 2, "A1"},
	{232, 5, 2, "Drei"},
	{232, 10, 2, "Magenta"},
	/* Poland */
	{260, 1, 2, "Plus"},
	{260, 2, 2, "T-Mobile PL"},
	{260, 3, 2, "Orange PL"},
	{260, 6, 2, "Play"},
	/* Sweden */
	{240, 1, 2, "Telia"},
	{240, 7, 2, "Tele2"},
	{240, 8, 2, "Telenor SE"},
	/* Norway */
	{242, 1, 2, "Telenor"},
	{242, 2, 2, "Telia NO"},
	/* Denmark */
	{238, 1, 2, "TDC"},
	{238, 2, 2, "Telenor DK"},
	{238, 20, 2, "Telia DK"},
	/* Finland */
	{244, 5, 2, "Elisa"},
	{244, 12, 2, "DNA"},
	{244, 91, 2, "Telia FI"},
	/* Ireland */
	{272, 1, 2, "Vodafone IE"},
	{272, 2, 2, "Three IE"},
	{272, 11, 2, "eir"},
	/* Portugal */
	{268, 1, 2, "Vodafone PT"},
	{268, 3, 2, "NOS"},
	{268, 6, 2, "MEO"},
	/* Greece */
	{202, 1, 2, "Cosmote"},
	{202, 5, 2, "Vodafone GR"},
	{202, 10, 2, "Wind GR"},
	/* Czechia */
	{230, 1, 2, "T-Mobile CZ"},
	{230, 2, 2, "O2 CZ"},
	{230, 3, 2, "Vodafone CZ"},
	/* Hungary */
	{216, 1, 2, "Telenor HU"},
	{216, 30, 2, "T-Mobile HU"},
	{216, 70, 2, "Vodafone HU"},
	/* Romania */
	{226, 1, 2, "Vodafone RO"},
	{226, 10, 2, "Orange RO"},
	/* Russia */
	{250, 1, 2, "MTS"},
	{250, 2, 2, "MegaFon"},
	{250, 11, 2, "Tele2 RU"},
	{250, 99, 2, "Beeline"},
	/* Ukraine */
	{255, 1, 2, "Vodafone UA"},
	{255, 6, 2, "Kyivstar"},
	{255, 3, 2, "Kyivstar"},
	/* China */
	{460, 0, 2, "China Mobile"},
	{460, 1, 2, "China Unicom"},
	{460, 11, 2, "China Telecom"},
	/* Japan */
	{440, 10, 2, "NTT docomo"},
	{440, 20, 2, "SoftBank"},
	{440, 50, 2, "KDDI"},
	{440, 51, 2, "KDDI"},
	/* South Korea */
	{450, 5, 2, "SK Telecom"},
	{450, 6, 2, "LG U+"},
	{450, 8, 2, "KT"},
	/* India */
	{404, 10, 2, "Airtel"},
	{404, 11, 2, "Vodafone Idea"},
	{404, 20, 2, "Vodafone Idea"},
	{404, 45, 2, "Airtel"},
	{405, 840, 3, "Jio"},
	/* Australia */
	{505, 1, 2, "Telstra"},
	{505, 2, 2, "Optus"},
	{505, 3, 2, "Vodafone AU"},
	/* Brazil */
	{724, 2, 2, "TIM BR"},
	{724, 5, 2, "Claro BR"},
	{724, 10, 2, "Vivo"},
	{724, 31, 2, "Oi"},
	/* Mexico */
	{334, 20, 3, "Telcel"},
	{334, 30, 3, "Movistar MX"},
	{334, 50, 3, "AT&T MX"},
	/* South Africa */
	{655, 1, 2, "Vodacom"},
	{655, 2, 2, "Telkom SA"},
	{655, 7, 2, "Cell C"},
	{655, 10, 2, "MTN"},
	/* Israel */
	{425, 1, 2, "Partner"},
	{425, 2, 2, "Cellcom"},
	{425, 3, 2, "Pelephone"},
	/* Saudi Arabia / UAE / Qatar */
	{420, 1, 2, "STC"},
	{420, 2, 2, "Mobily"},
	{420, 3, 2, "Zain SA"},
	{424, 2, 2, "Etisalat"},
	{424, 3, 2, "du"},
	{427, 1, 2, "Ooredoo QA"},
	{427, 2, 2, "Vodafone QA"},
	/* Egypt */
	{602, 1, 2, "Orange EG"},
	{602, 2, 2, "Vodafone EG"},
	{602, 3, 2, "Etisalat EG"},
	{602, 4, 2, "WE"},
};

struct mcc_country {
	unsigned short mcc;
	const char *name;
};

static const struct mcc_country countries[] = {
	{202, "Greece"}, {204, "Netherlands"}, {206, "Belgium"}, {208, "France"}, {214, "Spain"}, {216, "Hungary"},
	{222, "Italy"}, {226, "Romania"}, {228, "Switzerland"}, {230, "Czechia"}, {232, "Austria"}, {234, "United Kingdom"},
	{238, "Denmark"}, {240, "Sweden"}, {242, "Norway"}, {244, "Finland"}, {250, "Russia"}, {255, "Ukraine"},
	{260, "Poland"}, {262, "Germany"}, {268, "Portugal"}, {272, "Ireland"}, {286, "Turkey"}, {302, "Canada"},
	{310, "United States"}, {311, "United States"}, {334, "Mexico"}, {404, "India"}, {405, "India"}, {420, "Saudi Arabia"},
	{424, "United Arab Emirates"}, {425, "Israel"}, {427, "Qatar"}, {440, "Japan"}, {450, "South Korea"},
	{460, "China"}, {505, "Australia"}, {602, "Egypt"}, {655, "South Africa"}, {724, "Brazil"},
};

const char *plmn_operator_name(int mcc, int mnc, int mnc_digits)
{
	if (mcc < 0 || mcc > 999 || mnc < 0 || mnc > 999 || (mnc_digits != 2 && mnc_digits != 3)) return NULL;
	if (mnc >= (mnc_digits == 2 ? 100 : 1000)) return NULL;
	for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); i++) {
		const struct plmn_name *e = &operators[i];
		if (e->mcc == (unsigned short)mcc && e->mnc == (unsigned short)mnc && e->digits == (unsigned char)mnc_digits)
			return e->name;
	}
	return NULL;
}

const char *plmn_country_name(int mcc)
{
	if (mcc < 0 || mcc > 999) return NULL;
	for (size_t i = 0; i < sizeof(countries) / sizeof(countries[0]); i++)
		if (countries[i].mcc == (unsigned short)mcc) return countries[i].name;
	return NULL;
}
