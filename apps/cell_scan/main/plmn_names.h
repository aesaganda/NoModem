/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Built-in PLMN (MCC/MNC) -> operator and country names for readable scan output. This is a local convenience table,
 * NOT data broadcast by the cell: the cell only sends the MCC/MNC digits. Unknown networks return NULL. Plain C. */
#ifndef PLMN_NAMES_H_
#define PLMN_NAMES_H_

/* mnc_digits is 2 or 3; mnc is the number of those digits (e.g. 286, 1, 2 = 286-01). */
const char *plmn_operator_name(int mcc, int mnc, int mnc_digits);
/* Country name from the MCC (3 digits, e.g. 286 -> "Turkey"), or NULL. */
const char *plmn_country_name(int mcc);

#endif
