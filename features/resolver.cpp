// resolver.cpp - desync felismeres.
//
// Elv: az animacio szimulalja a zero / min / max lab-yaw-t (animations.cpp), a resolver azt valasztja, amelyik szimulacio
// a SZERVER altal kuldott adatot adja vissza. Ket jel van (mind a szimulalt allapotok es a valos rekord osszevetese):
//   1. mozgas:  6-os layer lejatszasi sebesseg + ciklus (egymast keresztellenorzik)
//   2. allas:   3-as layer (ADJUST), a lab-yaw ugrasat jelzi (LBY frissites / snap)
//   4. tapasztalat: jatekosonkent es allapotonkent (all / mozog / levegoben) szamolja, melyik irany talalt / melyik nem; ha nincs meres, ebbol dont.
//   3. yaw-trend (tanulo): a latszolagos eye yaw ugrasanak elojele / a celpontunkhoz viszonyitott oldal adja az oldalt. Az elojel-
//      megfeleltetest es a megbizhatosagot menet kozben az eros layer-meresekbol tanulja, es csak bizonyitott egyezes utan szamit.
// Ha nincs meres, a resolver nem tippel: a brute (get_brute_angle) dolgozik.
//
// A fajl masodik fele a "vezetekek": extrapolacio, fal-eszleles, loves-eventek, loves <-> talalat parositas (valtozatlan az eredetibol).
#include <algorithm>
#include <cmath>
#include <cfloat>
#include <cstdlib>
#include <string>
#include "../include_cheat.h"

namespace
{
	constexpr int MAX_PLAYERS = 64;
	constexpr resolver_direction CAND[3] = { resolver_direction::resolver_zero, resolver_direction::resolver_min, resolver_direction::resolver_max };

	// hogyan szuletett a dontes
	enum { HOW_NONE, HOW_MOVE, HOW_MOVE2, HOW_STAND, HOW_HINT, HOW_PRIOR, HOW_HOLD, HOW_ACC, HOW_JIT };
	// miert nem sikerult a meres
	enum { WHY_OK, WHY_AIR, WHY_SLOW, WHY_NOSIM, WHY_NOCHOKE, WHY_WEAK, WHY_CONFLICT, WHY_NOEVENT, WHY_VETO, WHY_DISTRUST, WHY_DEFENSIVE, WHY_JITTER, WHY_INCONSISTENT };
	// jitter fajta: nincs / gyors (minden frissitesnel valt) / lassu (szabalyos idokozonkent valt)
	enum { JIT_NONE, JIT_FAST, JIT_SLOW };

	struct signal_t
	{
		int dir = -1;              // index a CAND tombben (0 zero, 1 min, 2 max) vagy -1
		float err = 1.f, margin = 0.f;
		bool strong = false;
		int how = HOW_NONE, why = WHY_WEAK;
		int vote = -1;             // gyenge, de iranyt mutato jel (nem dontes): a tobb rekordon at gyujtott bizonyitekhoz
		float vote_w = 0.f;
	};

	struct decision_t { int tick = -1, how = HOW_NONE, err = 100, margin = 0, why = WHY_OK, jit = JIT_NONE; };

	// 5. JITTER. A mert (eros) oldalak (1 = min, 2 = max) szegmensei: egy szegmens = egymas utani azonos oldalu meresek.
	// t0 / t1: az elso / utolso meres szerver-ticke, r0 / r1: ugyanez rekord-szamlaloval (a gyors jitter parosan valt).
	struct seg_t { int side = 0, t0 = 0, t1 = 0, r0 = 0, r1 = 0; };

	struct track_t
	{
		unsigned long long xuid = 0;                                     // kinek a trackje (slot ujrahasznalat ellen)
		int last_tick = 0, consecutive_misses = 0, distrust_until = 0;   // 3 egymas utani miss -> 3 mp-ig csak a brute dolgozik
		int miss_dir = -1, miss_tick = 0;
		int lc_misses = 0;                                               // egymas utani lag comp (defensive / breaking lc) missek: a 2.-nal mar dolgozik a brute
		float ev[2][3] = {};                                         // tobb rekordon at gyujtott bizonyitek [default/flip][zero/min/max]
		int ev_tick = 0;
		int hold_dir = -1, hold_tick = 0, hold_mode = 0;                 // utolso meres + a mod (default/flip), amiben szuletett: jitternel a flip-modban mas az oldal
		float hold_eye = 0.f;                                            // az eye yaw a meresnel (allva / lassan a folytonossag ellenorzesehez)
		float prev_eye = 0.f;                                            // az elozo rekord eye yaw-ja (yaw-trend)
		bool have_prev_eye = false;
		seg_t seg[6];                                                  // az utolso mert oldal-szegmensek (jitter felismeres), legujabb a vegen
		int nseg = 0, rec_n = 0;                                         // szegmensek szama; rekord-szamlalo (minden frissites)
		decision_t dec[64];                                            // a dontesek a loves-logokhoz (tick & 63)
		int state = 0, note_tick = -100000;                              // allapot-bitek (ST_*) es az utolso allapot-naplo tickje
	} tracks[MAX_PLAYERS + 1];

	track_t& track_of(const int index) { return tracks[std::clamp(index, 0, MAX_PLAYERS)]; }

	// 3. YAW-TREND jelek (elojel +1 / -1): [0] az eye yaw ugrasanak iranya, [1] az oldal, amerre az eye yaw a celpontunkhoz kepest all.
	// Hogy az elojel melyik oldalnak (min / max) felel meg, es mennyire megbizhato, az eros layer-meresekbol tanulodik (globalis, lassan felejt).
	struct hint_cal_t
	{
		float same = 0.f, flip = 0.f;
		void learn(const int sign, const int measured_side) { same *= .97f; flip *= .97f; (sign * measured_side > 0 ? same : flip) += 1.f; }
		float total() const { return same + flip; }
		float reliability() const { return total() > 0.f ? std::max(same, flip) / total() : 0.f; }
		int mapping() const { return same >= flip ? 1 : -1; }
		bool usable() const { return total() >= 6.f && reliability() >= .75f; }
	} g_hint[2];                                   // globalis (tartalek): csak akkor, ha a jatekosnak meg nincs sajat kalibracioja
	hint_cal_t hints[MAX_PLAYERS + 1][2];        // jatekosonkent (ugyanaz az AA-konvencio): a sajat kalibracio elsobbseget elvez

	// a jatekos sajat kalibracioja, ha mar van eleg adata (4+ eros meres); kulonben a globalis
	const hint_cal_t& hint_for(const int index, const int k)
	{
		const auto& own = hints[std::clamp(index, 0, MAX_PLAYERS)][k];
		return own.total() >= 4.f ? own : g_hint[k];
	}

	// 4. TAPASZTALAT. Allapot (stance): 0 all, 1 mozog, 2 levegoben, 3 lassu mozgas (<30). Minden (stance, irany) parra: w = erosen mert vagy talalt, l = mellelott.
	// Lassan felejt (20 mp felezesi ido), igy a tobbszori kitekintes alatt megmarad, de uj kor / uj jatekos utan elmosodik.
	int stance_of(const lag_record_t& r)
	{
		if (!(r.m_flags & FL_ONGROUND)) return 2;
		if (r.m_velocity.Length2D() < 10.f || (r.m_layers[6].m_flWeight == 0.f && r.m_layers[6].m_flPlaybackRate < 0.000001f)) return 0;
		return r.m_velocity.Length2D() < 30.f ? 3 : 1;   // 3: lassu mozgas (ott nincs layer-jel, kulon tapasztalat)
	}
	int cand_index(const resolver_direction d) { return d == resolver_direction::resolver_zero ? 0 : d == resolver_direction::resolver_min ? 1 : d == resolver_direction::resolver_max ? 2 : -1; }

	struct stats_t
	{
		float w[4][3] = {}, l[4][3] = {};
		int stamp = 0;
		void age(const int now)
		{
			if (now < stamp - time_to_ticks(5.f)) { *this = stats_t{}; stamp = now; return; }   // nagy visszaugras: uj palya / meccs
			if (stamp && now > stamp)
			{
				const float f = std::exp2(-static_cast<float>(now - stamp) / static_cast<float>(time_to_ticks(20.f)));
				for (auto& a : w) for (auto& x : a) x *= f;
				for (auto& a : l) for (auto& x : a) x *= f;
			}
			if (now > stamp) stamp = now;
		}
		float n(const int st) const { float v = 0.f; for (int d = 0; d < 3; ++d) v += w[st][d] + l[st][d]; return v; }
		float post(const int st, const int d) const { return (w[st][d] + .4f) / (w[st][d] + l[st][d] + .8f); }
		// a legjobb irany, ha elegge egyertelmu: legalabb 3 esemeny, >= 65% es legalabb 15 pontos elony a masodik elott; kulonben -1
		int best(const int st, float& p) const
		{
			if (n(st) < 3.f) return -1;
			int b = 0;
			for (int d = 1; d < 3; ++d) if (post(st, d) > post(st, b)) b = d;
			float second = 0.f;
			for (int d = 0; d < 3; ++d) if (d != b) second = std::max(second, post(st, d));
			p = post(st, b);
			return p >= .65f && p - second >= .15f ? b : -1;
		}
	} stats[MAX_PLAYERS + 1];

	// a roll iranyok (min_min / min_extra, max_max / max_extra) a min / max szimulacio masolatai: az oldaluk szamit
	int side_index(const resolver_direction d)
	{
		switch (d)
		{
		case resolver_direction::resolver_min_min: case resolver_direction::resolver_min_extra: return 1;
		case resolver_direction::resolver_max_max: case resolver_direction::resolver_max_extra: return 2;
		default: return cand_index(d);
		}
	}

	// loves utan: az irany, AMIVEL LOTTUNK (m_shot_dir, az aimbot a lovesnel allitja), talalt (win) vagy mellement (loss).
	// Az m_setup_dir az animaciokori irany: azota a brute / a meres atallithatta, a loves mar a masikkal ment.
	void stats_credit(const int index, const lag_record_t& rec, const bool win, const float amount, const int now)
	{
		const int d = side_index(rec.m_shot_dir);
		if (d < 0 || index < 0 || index > MAX_PLAYERS) return;
		auto& sts = stats[index];
		sts.age(now);
		(win ? sts.w : sts.l)[stance_of(rec)][d] += amount;
	}

	float spread3(const float* e) { return std::max({ e[0], e[1], e[2] }) - std::min({ e[0], e[1], e[2] }); }

	// a 3 jelolt kozul a legkisebb hibaju, ha a hiba elegge kicsi ES a masodiktol elegge kulonbozik: az elony legalabb min_margin,
	// es legalabb `ratio` * a legjobb hiba (a kozos modellhiba - pl. rossz sebesseg-becsles - mindharom jeloltet egyformaan eltolja,
	// ilyenkor a nagy abszolut hiba nem baj, ha az egyik jelolt aranyosan sokkal jobb). Sikertelennel is kitolti a legjobb hibat / elonyt.
	int pick3(const float* e, const float max_err, const float min_margin, const float ratio, float& best_err, float& best_margin)
	{
		int b = 0;
		for (int i = 1; i < 3; ++i)
			if (e[i] < e[b]) b = i;
		float second = FLT_MAX;
		for (int i = 0; i < 3; ++i)
			if (i != b) second = std::min(second, e[i]);
		best_err = e[b];
		best_margin = second - e[b];
		return best_err <= max_err && best_margin >= std::max(min_margin, ratio * best_err) ? b : -1;
	}

	// 1. MOZGAS: 6-os layer. A lejatszasi sebesseg es a ciklus is a valos oldalt koveti; ha a ketto ellentmond, nincs dontes.
	signal_t sig_move(const lag_record_t* r)
	{
		signal_t s;
		const auto& L6 = r->m_layers[6];
		const float real = L6.m_flPlaybackRate;
		if (!(r->m_flags & FL_ONGROUND)) { s.why = WHY_AIR; return s; }
		if (r->m_velocity.Length2D() < 10.f || !std::isfinite(real) || real <= 0.f || L6.m_flWeight <= .08f) { s.why = WHY_SLOW; return s; }
		const float advance = std::max(real * ticks_to_time(std::max(1, r->m_lagamt)), 1e-4f);
		float er[3], ec[3];
		for (int i = 0; i < 3; ++i)
		{
			const auto& sim = r->m_state[CAND[i]].m_own_layers[6];
			if (!std::isfinite(sim.m_flPlaybackRate) || !std::isfinite(sim.m_flCycle)) { s.why = WHY_NOSIM; return s; }
			er[i] = std::fabs(sim.m_flPlaybackRate - real) / real;
			float dc = sim.m_flCycle - L6.m_flCycle;
			dc -= std::round(dc);
			ec[i] = std::fabs(dc) / advance;
		}
		float re, rm, ce, cm;
		const int br = pick3(er, .20f, .04f, .5f, re, rm), bc = pick3(ec, .25f, .05f, .5f, ce, cm);
		s.err = re; s.margin = std::min(rm, 1.f);   // sikertelennel is kiirjuk (a sebesseg-jel hibaja / elonye), mennyire volt kozel
		if (br >= 0 && bc >= 0 && br != bc) { s.why = WHY_CONFLICT; return s; }
		if (br < 0 && bc < 0) { s.why = spread3(er) < .02f && spread3(ec) < .02f ? WHY_NOCHOKE : WHY_WEAK; return s; }
		const bool agree = br >= 0 && bc >= 0;
		const float single_margin = br >= 0 ? rm : cm;
		if (!agree && single_margin < .08f) { s.why = WHY_WEAK; if (r->m_velocity.Length2D() >= 30.f) { s.vote = br >= 0 ? br : bc; s.vote_w = single_margin; } return s; }   // lassu mozgasnal (a lejatszasi sebesseg keves) nem gyujtunk   // egy jel, alig jobb a masodiknal: nem meres (a hitscan safe pontot kap)
		s.dir = br >= 0 ? br : bc;
		s.err = br >= 0 ? re : ce;
		s.margin = single_margin;
		s.strong = true;
		s.how = agree ? HOW_MOVE2 : HOW_MOVE;
		s.why = WHY_OK;
		return s;
	}

	// 2. ALLAS: 3-as layer (ADJUST / IDLE_ADJUST). A lab-yaw ugrasa inditja el; az a szimulalt irany nyer, amelyik ugyanazt a
	// sequence-t / weight-et / ciklust adja. Ha mindharom egyforma (nincs esemeny, vagy nincs choke) -> nincs meres.
	signal_t sig_stand(const lag_record_t* r)
	{
		signal_t s;
		const auto& L3 = r->m_layers[3];
		if (!std::isfinite(L3.m_flWeight) || !std::isfinite(L3.m_flCycle)) { s.why = WHY_NOSIM; return s; }
		float e[3];
		for (int i = 0; i < 3; ++i)
		{
			const auto& sim = r->m_state[CAND[i]].m_own_layers[3];
			if (!std::isfinite(sim.m_flWeight) || !std::isfinite(sim.m_flCycle)) { s.why = WHY_NOSIM; return s; }
			e[i] = (sim.m_nSequence != L3.m_nSequence ? .5f : 0.f) + std::fabs(sim.m_flWeight - L3.m_flWeight) + std::fabs(sim.m_flCycle - L3.m_flCycle);
		}
		const int b = pick3(e, .15f, .35f, 0.f, s.err, s.margin);
		if (b < 0) { s.why = spread3(e) < .02f ? (r->m_lagamt > 1 ? WHY_NOEVENT : WHY_NOCHOKE) : WHY_WEAK; return s; }
		s.dir = b; s.strong = true; s.how = HOW_STAND; s.why = WHY_OK;
		return s;
	}

	signal_t fuse(const lag_record_t* r, const bool standing) { return standing ? sig_stand(r) : sig_move(r); }

	bool three_way_only() { return vars::aim.resolver_mode && vars::aim.resolver_mode->get<int>() != 0; }

	// az utolso ervenyes irany (kizarolag) a ciklusokhoz: harom utas modban a roll iranyok nem kellenek
	resolver_direction dir_end() { return three_way_only() ? resolver_direction::resolver_max_extra : resolver_direction::resolver_direction_max; }

	// mennyi ideig ervenyes az utolso meres: allva a layer 3 esemenyek ritkak (LBY-frissites ~1,1 mp), ezert hosszan; lassu mozgasnal kozepesen;
	// levegoben 2 mp; egyebkent 1 mp. Allva / lassan csak akkor, ha az eye yaw nem ugrott (a statikus oldal nem valtozott).
	float hold_seconds(const lag_record_t& r, const float hold_eye)
	{
		if (!(r.m_flags & FL_ONGROUND)) return 2.f;
		const bool steady = std::abs(math::normalize_float(r.m_eye_angles.y - hold_eye)) < 20.f;
		const float spd = r.m_velocity.Length2D();
		if (spd < 10.f) return steady ? 3.5f : 1.f;
		if (spd < 30.f) return steady ? 2.5f : 1.f;
		return 1.f;
	}

	// A jitter-elorejelzes pontossaga eles adaton: minden eros meres elott megnezzuk, mit josolt volna a minta (ok = egyezett, bad = nem)
	int jp_ok[3] = {}, jp_bad[3] = {};

	// Egy eros, oldalt (min / max) mutato meres bejegyzese. Nulla (kozep) meres vagy 5 mp szunet: a minta elavult.
	void jit_note(track_t& t, const int side, const int now)
	{
		if (side != 1 && side != 2) { t.nseg = 0; return; }
		if (t.nseg > 0 && now - t.seg[t.nseg - 1].t1 > time_to_ticks(5.f)) t.nseg = 0;
		if (t.nseg > 0 && t.seg[t.nseg - 1].side == side) { t.seg[t.nseg - 1].t1 = now; t.seg[t.nseg - 1].r1 = t.rec_n; return; }
		if (t.nseg == 6) { for (int i = 0; i < 5; ++i) t.seg[i] = t.seg[i + 1]; --t.nseg; }
		t.seg[t.nseg++] = seg_t{ side, now, now, t.rec_n, t.rec_n };
	}

	struct jitter_t { int kind = JIT_NONE, side = -1; };   // side: az elorejelzett oldal (1 min, 2 max) vagy -1 (nem biztos)

	// Jitter felismeres CSAK meresekbol (nincs talalgatas): legalabb 4 egymas utani, valtakozo oldalu szegmens kell.
	//  - gyors: minden szegmens parosan ismetlodo rekordokon van (az oldal a rekord paritasat koveti) -> a kovetkezo rekord oldala szamolhato
	//  - lassu: a valtasok idopontja (a ket szegmens kozti resbol becsulve) szabalyos idokozonkent kovetkezik -> az aktualis fazis szamolhato,
	//    de csak ha a becsult idopont nem esik egy valtas hataraba (kulonben nincs elorejelzes: a hitscan safe pontot kap)
	jitter_t jit_eval(const track_t& t, const int now)
	{
		jitter_t j;
		if (t.nseg < 5) return j;   // 5 szegmens = 4 valtas
		const auto& z = t.seg[t.nseg - 5];
		const auto& a = t.seg[t.nseg - 4];
		const auto& b = t.seg[t.nseg - 3];
		const auto& c = t.seg[t.nseg - 2];
		const auto& d = t.seg[t.nseg - 1];
		if (now - d.t1 > time_to_ticks(5.f)) return j;

		// gyors
		const seg_t* q[5] = { &z, &a, &b, &c, &d };
		bool fast = d.r1 - z.r0 <= 9;   // az 5 szegmens legfeljebb 10 rekordon belul van (a ritka hibas meres ne adjon latszolagos valtakozast)
		for (const auto* e : q)
			if ((e->r1 - e->r0) % 2 != 0 || ((e->side + e->r0) & 1) != ((z.side + z.r0) & 1)) { fast = false; break; }
		if (fast)
		{
			j.kind = JIT_FAST;
			const int dr = t.rec_n - d.r1;
			if (dr >= 0 && dr <= 4) j.side = dr % 2 ? 3 - d.side : d.side;
			return j;
		}

		// lassu: a 4 valtas kozotti 3 idokoz egyezzen
		const float sa = (z.t1 + a.t0) * .5f, ua = (a.t0 - z.t1) * .5f;
		const float sb = (a.t1 + b.t0) * .5f, ub = (b.t0 - a.t1) * .5f;
		const float sc = (b.t1 + c.t0) * .5f, uc = (c.t0 - b.t1) * .5f;
		const float sd = (c.t1 + d.t0) * .5f, ud = (d.t0 - c.t1) * .5f;
		const float p0 = sb - sa, p1 = sc - sb, p2 = sd - sc, period = (sd - sa) / 3.f;
		if (period < 6.f || period > static_cast<float>(time_to_ticks(3.f))) return j;
		if (std::max({ ua, ub, uc, ud }) > .25f * period) return j;   // a valtas idopontja legfeljebb a periodus negyedevel lehet bizonytalan (kulonben a szabalyossag nem bizonyithato)
		if (std::abs(p0 - p1) > ua + 2.f * ub + uc + .15f * std::max(p0, p1) || std::abs(p1 - p2) > ub + 2.f * uc + ud + .15f * std::max(p1, p2)) return j;
		j.kind = JIT_SLOW;
		const float e = static_cast<float>(now) - sd;
		const float tol = ud + .15f * period;
		const int k0 = static_cast<int>(std::floor((e - tol) / period)), k1 = static_cast<int>(std::floor((e + tol) / period));
		if (k0 == k1 && k0 >= 0 && k0 <= 2) j.side = k0 % 2 ? 3 - d.side : d.side;
		return j;
	}

	// REKORD-KONZISZTENCIA: egy rekordot csak akkor merunk / tanulunk belole, ha az adatai ertelmesek. A hataroknal szandekosan lazak vagyunk:
	// csak az egyertelmuen hibas adatot (NaN / vegtelen, lehetetlen tartomany, ervenytelen ido) dobjuk el - egy hamis pozitiv a resolvert kapcsolna ki az adott rekordra.
	enum { INC_NONFINITE = 1, INC_RANGE = 2, INC_TIME = 4 };
	enum { ST_DEF = 1, ST_INC = 2, ST_JFAST = 4, ST_JSLOW = 8, ST_DISTRUST = 16 };
	int rec_total = 0, rec_fault[3] = {}, rec_lag_sum = 0, rec_lag_max = 0;   // halozati / konzisztencia statisztika (a program indulasa ota)
	void state_log(int idx, int bit, bool on);   // lejjebb van (kiiras)

	template<typename R> unsigned check_consistency(const R& r)
	{
		unsigned f = 0;
		const auto fin = [](const float v) { return std::isfinite(v); };
		if (!fin(r.m_origin.x) || !fin(r.m_origin.y) || !fin(r.m_origin.z) || !fin(r.m_velocity.x) || !fin(r.m_velocity.y) || !fin(r.m_velocity.z)
			|| !fin(r.m_eye_angles.x) || !fin(r.m_eye_angles.y) || !fin(r.m_duckamt) || !fin(r.m_simtime))
			f |= INC_NONFINITE;
		for (int i = 0; i < 13; ++i)
			if (!fin(r.m_layers[i].m_flCycle) || !fin(r.m_layers[i].m_flWeight) || !fin(r.m_layers[i].m_flPlaybackRate))
				f |= INC_NONFINITE;
		for (int i = 0; i < 24; ++i)
			if (!fin(r.m_poses[i]))
				f |= INC_NONFINITE;
		if (f)
			return f;   // NaN-nal a tobbi osszehasonlitas ertelmetlen

		if (r.m_duckamt < -.01f || r.m_duckamt > 1.01f)
			f |= INC_RANGE;
		if (std::abs(r.m_velocity.x) > 4000.f || std::abs(r.m_velocity.y) > 4000.f || std::abs(r.m_velocity.z) > 4000.f)
			f |= INC_RANGE;
		if (std::abs(r.m_origin.x) > 40000.f || std::abs(r.m_origin.y) > 40000.f || std::abs(r.m_origin.z) > 40000.f)
			f |= INC_RANGE;
		if (std::abs(r.m_eye_angles.x) > 360.f || std::abs(r.m_eye_angles.y) > 100000.f)
			f |= INC_RANGE;
		for (int i = 0; i < 13; ++i)
		{
			const auto& l = r.m_layers[i];
			if (l.m_flCycle < -.01f || l.m_flCycle > 1.01f || l.m_flWeight < -.01f || l.m_flWeight > 1.01f || std::abs(l.m_flPlaybackRate) > 50.f || l.m_nSequence < 0 || l.m_nSequence > 4096)
				f |= INC_RANGE;
		}
		for (int i = 0; i < 24; ++i)
			if (std::abs(r.m_poses[i]) > 1000.f)
				f |= INC_RANGE;

		if (r.m_simtime <= 0.f || r.m_lagamt < 1 || r.m_lagamt > 64)
			f |= INC_TIME;
		return f;
	}

	// allapot-valtas naplo: csak a valtasnal ir ki, es legfeljebb 16 tickenkent jatekosonkent (a villogas ne spameljen)
	inline void state_bit(track_t& t, const int idx, const int now, const int bit, const bool on)
	{
		if (((t.state & bit) != 0) == on)
			return;
		t.state = on ? (t.state | bit) : (t.state & ~bit);
		if (now - t.note_tick >= 16 || now < t.note_tick)
		{
			t.note_tick = now;
			state_log(idx, bit, on);
		}
	}

	// Egyetlen resolver-dontes egy rekordra.
	template<typename L> void decide(C_CSPlayer* p, lag_record_t* r, L* log)
	{
		if (!local_player || !p || !r || !log || r->m_index < 0 || r->m_index > MAX_PLAYERS || !p->is_enemy() || p->get_player_info().fakeplayer) return;
		auto& t = tracks[r->m_index];
		const int now = r->m_server_tick;
		// MAS JATEKOS ugyanabban a slotban (kilepes / belepes): minden tanult adat (track, tapasztalat, yaw-kalibracio) tiszta lap
		const auto xuid = static_cast<unsigned long long>(p->get_player_info().xuid);
		if (t.xuid != xuid)
		{
			t = track_t{};
			stats[r->m_index] = stats_t{};
			hints[r->m_index][0] = hints[r->m_index][1] = hint_cal_t{};
			// a regi jatekos fuggoben levo lovesei se keruljenek at az ujhoz
			const auto idx = r->m_index;
			for (auto* q : { &resolver::shots, &resolver::current_shots, &resolver::unapproved_shots })
				q->erase(std::remove_if(q->begin(), q->end(), [idx](const resolver::shot_t& sh) { return sh.enemy_index == idx; }), q->end());
			t.xuid = xuid;
		}
		else if (t.last_tick && now - t.last_tick > time_to_ticks(3.f)) { t = track_t{}; t.xuid = xuid; }   // halal / ujraszuletes / dormant utan tiszta lap
		t.last_tick = now;
		++t.rec_n;

		// KONZISZTENCIA: ertelmetlen adat (NaN, lehetetlen tartomany, ervenytelen ido) -> nincs meres / tanulas, safe pont, a miss nem a resolver hibaja
		++rec_total;
		rec_lag_sum += std::clamp(r->m_lagamt, 0, 64);
		rec_lag_max = std::max(rec_lag_max, std::clamp(r->m_lagamt, 0, 64));
		const unsigned inc = check_consistency(*r);
		for (int b = 0; b < 3; ++b)
			if (inc & (1u << b))
				++rec_fault[b];
		state_bit(t, r->m_index, now, ST_INC, inc != 0);
		state_bit(t, r->m_index, now, ST_DEF, r->m_tickbase_shift);
		if (inc)
		{
			r->m_measured = false;
			t.dec[now & 63] = decision_t{ now, HOW_NONE, 100, 0, WHY_INCONSISTENT, JIT_NONE };
			return;
		}

		// DEFENSIVE: az ellenfel tickbase-shiftelt (a simtime visszalepett / ismetlodott) -> az animacio es a szog ilyenkor nem hiteles.
		// Nincs meres / hold / tanulas, a hitscan safe pontot kap, a slot iranya valtozatlan. A miss sem szamit resolver-missnek.
		if (r->m_tickbase_shift)
		{
			r->m_measured = false;
			t.dec[now & 63] = decision_t{ now, HOW_NONE, 100, 0, WHY_DEFENSIVE, JIT_NONE };
			return;
		}

		const bool standing = (r->m_flags & FL_ONGROUND) && (r->m_velocity.Length2D() < 10.f || (r->m_layers[6].m_flWeight == 0.f && r->m_layers[6].m_flPlaybackRate < 0.000001f));   // megallas utan a 6-os layer sulya meg lecseng: a sebesseg donti el
		signal_t s = r->m_lagamt > 1 ? fuse(r, standing) : signal_t{ -1, 1.f, 0.f, false, HOW_NONE, WHY_NOCHOKE };   // lag 1: nincs choke, a szimulalt iranyok egyformak
		// JITTER: az eros meresekbol oldal-szegmenseket epitunk; felismert jitternel nincs hold / prior / gyujtes / yaw-trend
		// (ezek jitternel 50%-ban a rossz oldalt adnak), csak a mert oldal vagy az igazolt periodusbol szamolt fazis szamit.
		if (!r->m_shot && s.dir > 0 && s.strong)
		{
			const auto pre = jit_eval(t, now);   // mit josolt volna a minta erre a rekordra? (validalas)
			if (pre.kind != JIT_NONE && pre.side > 0) (pre.side == s.dir ? jp_ok : jp_bad)[pre.kind]++;
		}
		if (!r->m_shot && s.dir >= 0 && s.strong) jit_note(t, s.dir, now);
		const auto jit = r->m_shot ? jitter_t{} : jit_eval(t, now);
		state_bit(t, r->m_index, now, ST_JFAST, jit.kind == JIT_FAST);
		state_bit(t, r->m_index, now, ST_JSLOW, jit.kind == JIT_SLOW);
		// TOBBSZORI SZAMOLAS: a rekordok bizonyitekat modonkent osszegyujtjuk (0,4 mp felezesi ido). Az egyes gyenge jelek egyenkent keveset
		// mondanak, de ha ugyanarra az iranyra mutatnak, az mar mereskent szamit. A lovesi rekordokat nem gyujtjuk.
		if (!r->m_shot && jit.kind != JIT_NONE)
			for (auto& a : t.ev) for (auto& x : a) x = 0.f;
		if (!r->m_shot && jit.kind == JIT_NONE)
		{
			const int md = static_cast<int>(log->m_current_mode) & 1;
			if (t.ev_tick && now > t.ev_tick)
			{
				const float f = std::exp2(-static_cast<float>(now - t.ev_tick) / static_cast<float>(std::max(1, static_cast<int>(time_to_ticks(.4f)))));
				for (auto& a : t.ev) for (auto& x : a) x *= f;
			}
			t.ev_tick = now;
			const int voted = s.dir >= 0 ? s.dir : s.vote;
			if (voted >= 0)
			{
				t.ev[md][voted] += s.dir >= 0 ? 1.f : std::min(s.vote_w, .08f) * 8.f;   // gyenge jel: .04 -> .32, .08 -> .64
				for (int i = 0; i < 3; ++i) if (i != voted) t.ev[md][i] *= .6f;     // az ellentmondo jel gyorsan felulirja a regit (oldalvaltas)
			}
			if (s.dir < 0)
			{
				int b = 0;
				for (int i = 1; i < 3; ++i) if (t.ev[md][i] > t.ev[md][b]) b = i;
				float second = 0.f;
				for (int i = 0; i < 3; ++i) if (i != b) second = std::max(second, t.ev[md][i]);
				if (t.ev[md][b] >= 1.2f && t.ev[md][b] - second >= .8f)
				{
					s.dir = b; s.err = 0.f; s.margin = std::min((t.ev[md][b] - second) / 4.f, 1.f); s.strong = false; s.how = HOW_ACC; s.why = WHY_OK;
				}
			}
		}
		const bool measured = s.dir >= 0;
		r->m_measured = measured;
		t.dec[now & 63] = decision_t{ now, s.how, static_cast<int>(s.err * 100.f), static_cast<int>(s.margin * 100.f), measured ? WHY_OK : s.why, jit.kind };

		// LOVESI rekord (az ellenfel lott): kulon shot-slot, csak mert iranyt irunk bele, kulonben marad a brute
		if (r->m_shot)
		{
			if (measured) { log->m_mode[resolver_mode::resolver_shot].m_side[log->m_current_side].m_current_dir = CAND[s.dir]; log->m_unknown_shot = false; }
			return;
		}
		// yaw-trend jelek (csak desync-pitch mellett ertelmesek: a nem-AA jatekosnak nincs oldala)
		int hs[2] = { 0, 0 };
		if (std::abs(r->m_eye_angles.x) >= 60.f)
		{
			if (t.have_prev_eye)
			{
				const float dy = math::normalize_float(r->m_eye_angles.y - t.prev_eye);
				if (std::abs(dy) >= 20.f) hs[0] = dy < 0.f ? -1 : 1;
			}
			hs[1] = math::normalize_float(r->m_eye_angles.y - math::calc_angle(local_player->get_origin(), r->m_origin).y) < 0.f ? -1 : 1;
		}
		t.prev_eye = r->m_eye_angles.y;
		t.have_prev_eye = true;
		if (measured && s.strong && s.dir > 0)   // zero (0) nem oldal; min (1) = -1, max (2) = +1
			for (int k = 0; k < 2; ++k)
				if (hs[k]) { hints[r->m_index][k].learn(hs[k], s.dir == 2 ? 1 : -1); g_hint[k].learn(hs[k], s.dir == 2 ? 1 : -1); }

		const int st = stance_of(*r);
		auto& sts = stats[r->m_index];
		sts.age(now);
		if (measured && s.strong) sts.w[st][s.dir] += .15f;   // az eros meres is tapasztalat, de keves: egy folyamatos meres rekordonkent ne hizza fel (onerosito) a tapasztalatot

		state_bit(t, r->m_index, now, ST_DISTRUST, now < t.distrust_until);
		if (now < t.distrust_until) { t.dec[now & 63].why = WHY_DISTRUST; r->m_measured = false; return; }   // az irany a brute-e, nem a merese: a hitscan safe pontot kapjon    // 3 egymas utani miss: a brute dolgozik

		// nincs meres: bizonyitottan megbizhato yaw-trend jel (az ugras iranya elsobbseggel), kulonben a legutobbi meres 1 mp-ig (levegoben 2 mp-ig: ott nincs meres, az oldal viszont ugraskor nem valtozik)
		if (!measured && jit.kind == JIT_NONE)
			for (int k = 0; k < 2 && s.dir < 0; ++k)
				if (hs[k] && hint_for(r->m_index, k).usable())
				{
					s.dir = hs[k] * hint_for(r->m_index, k).mapping() > 0 ? 2 : 1;
					t.dec[now & 63] = decision_t{ now, HOW_HINT, static_cast<int>((1.f - hint_for(r->m_index, k).reliability()) * 100.f), 0, WHY_OK };
				}
		if (!measured && jit.kind != JIT_NONE)
		{
			t.dec[now & 63].why = WHY_JITTER;   // nincs meres: hold / prior helyett csak az igazolt fazis (vagy semmi -> safe pont)
			if (jit.side > 0) { s.dir = jit.side; t.dec[now & 63].how = HOW_JIT; t.dec[now & 63].why = WHY_OK; }
		}
		if (measured) { t.hold_dir = s.dir; t.hold_tick = now; t.hold_mode = static_cast<int>(log->m_current_mode); t.hold_eye = r->m_eye_angles.y; }
		else if (s.dir < 0 && jit.kind == JIT_NONE && t.hold_dir >= 0 && t.hold_mode == static_cast<int>(log->m_current_mode) && now - t.hold_tick >= 0 && now - t.hold_tick < time_to_ticks(hold_seconds(*r, t.hold_eye))) { s.dir = t.hold_dir; t.dec[now & 63].how = HOW_HOLD; t.dec[now & 63].why = WHY_OK; }

		// vegso tartalek: a tapasztalat (ebben az allapotban melyik irany talalt / melyik nem)
		if (s.dir < 0 && jit.kind == JIT_NONE)
		{
			float post = 0.f;
			const int b = sts.best(st, post);
			if (b >= 0)
			{
				s.dir = b;
				t.dec[now & 63] = decision_t{ now, HOW_PRIOR, static_cast<int>((1.f - post) * 100.f), 0, WHY_OK };
			}
		}

		// m_shots (baim / safety eszkalacio) lebontasa: biztosan mas iranyt latunk, mint amivel mellementunk, vagy 5 mp miss nelkul
		if (log->m_shots > 0)
		{
			if (measured && s.strong && t.miss_dir >= 0 && CAND[s.dir] != static_cast<resolver_direction>(t.miss_dir)) { log->m_shots = 0; t.miss_dir = -1; }
			else if (now - t.miss_tick > time_to_ticks(5.f)) log->m_shots = 0;
		}
		if (s.dir < 0) return;

		// miss utan 3 mp-ig ne valasszuk ujra azt, amivel mellementunk / ami a brute blacklistjen van (eros meres kivetel)
		auto& slot = log->m_mode[log->m_current_mode].m_side[log->m_current_side];
		auto dir = CAND[s.dir];
		// ROLL: a layer az oldalt (min / max) adja meg, a roll elojelet (+50 / -50 fok) viszont nem lehet merni -> azt a brute dontotte el.
		// A 4 roll irany: min_min (+50), min_extra (-50), max_max (-50), max_extra (+50). Ha a slot jelenleg roll-iranyon all, a mert oldal
		// ugyanazzal a roll-elojellel marad (kulonben a mert iranyunk felulirna a brute roll valasztasat).
		if (!three_way_only() && s.dir > 0)
		{
			const auto cur = slot.m_current_dir;
			const bool is_roll = cur == resolver_direction::resolver_min_min || cur == resolver_direction::resolver_max_max || cur == resolver_direction::resolver_min_extra || cur == resolver_direction::resolver_max_extra;
			if (is_roll)
			{
				const bool plus = lag_record_t::get_resolver_roll(cur) > 0.f;
				const auto rd = s.dir == 1 ? (plus ? resolver_direction::resolver_min_min : resolver_direction::resolver_min_extra) : (plus ? resolver_direction::resolver_max_extra : resolver_direction::resolver_max_max);
				if (!slot.m_blacklist[rd])   // a mar mellelott roll-irany nem kerul vissza
					dir = rd;
			}
		}
		if (!(measured && s.strong) && now - t.miss_tick < time_to_ticks(3.f) && ((t.miss_dir >= 0 && static_cast<int>(dir) == t.miss_dir) || slot.m_blacklist[dir]))
		{
			t.dec[now & 63].why = WHY_VETO;   // a mert irany a legutobbi miss / blacklist miatt nem kerult be
			r->m_measured = false;              // a slot masik (brute) iranyt tart: nem mert dontes
			return;
		}
		slot.m_current_dir = dir;
		if (measured) log->m_unknown = false;
	}

	std::string resolver_dir_name(const resolver_direction d)
	{
		switch (d)
		{
		case resolver_direction::resolver_networked: return _w("networked");
		case resolver_direction::resolver_zero:      return _w("middle");
		case resolver_direction::resolver_min:       return _w("min");
		case resolver_direction::resolver_max:       return _w("max");
		case resolver_direction::resolver_min_min:   return _w("min roll");
		case resolver_direction::resolver_max_max:   return _w("max roll");
		case resolver_direction::resolver_min_extra: return _w("min extra");
		case resolver_direction::resolver_max_extra: return _w("max extra");
		case resolver_direction::resolver_invalid:   return _w("none");
		default:                                     return _w("unknown");
		}
	}

	std::string resolver_mode_name(const resolver_mode m)
	{
		switch (m)
		{
		case resolver_mode::resolver_flip: return _w("flip");
		case resolver_mode::resolver_shot: return _w("shot");
		default:                           return _w("default");
		}
	}

	std::string how_name(const int how)
	{
		switch (how)
		{
		case HOW_MOVE:  return _w("measure");
		case HOW_MOVE2: return _w("measure+cycle");
		case HOW_STAND: return _w("stand");
		case HOW_HINT:  return _w("yaw");
		case HOW_PRIOR: return _w("prior");
		case HOW_HOLD:  return _w("hold");
		case HOW_ACC:   return _w("accum");
		case HOW_JIT:   return _w("jitter");
		default:        return _w("none");
		}
	}

	std::string jit_name(const int kind)
	{
		switch (kind)
		{
		case JIT_FAST: return _w("fast");
		case JIT_SLOW: return _w("slow");
		default:       return _w("none");
		}
	}

	std::string why_name(const int why)
	{
		switch (why)
		{
		case WHY_AIR:      return _w("air");
		case WHY_SLOW:     return _w("slow");
		case WHY_NOSIM:    return _w("nosim");
		case WHY_NOCHOKE:  return _w("nochoke");
		case WHY_WEAK:     return _w("weak");
		case WHY_CONFLICT: return _w("conflict");
		case WHY_NOEVENT:  return _w("noevent");
		case WHY_VETO:     return _w("veto");
		case WHY_DISTRUST: return _w("distrust");
		case WHY_DEFENSIVE: return _w("defensive");
		case WHY_JITTER:   return _w("jitter");
		case WHY_INCONSISTENT: return _w("inconsistent");
		default:           return _w("ok");
		}
	}
}

// ============================================================================
// bejovo rekord feldolgozasa
// ============================================================================

void resolver::resolve(C_CSPlayer* player, lag_record_t* record, lag_record_t* previous)
{
	if (!player || !record || !player->is_enemy())
		return;
	if (!record->m_shot)
		pitch_resolve(record);
	yaw_resolve(record, previous);
}

void resolver::pitch_resolve(lag_record_t* record)
{
	if (!record)
		return;
	const auto& log = player_log::get_log(record->m_index);
	if (globals::nospread && log.nospread.m_pitch_cycle % 2 && log.nospread.m_can_fake)
		record->m_eye_angles.x = -record->m_eye_angles.x;
	record->m_pitch_cycle = log.nospread.m_pitch_cycle;
}

float resolver::get_resolver_angle(const lag_record_t& record, resolver_direction direction, float eye_angle)
{
	constexpr float SIMULATED_OFFSET_SCALE = 2.f;
	if (direction != resolver_direction::resolver_max && direction != resolver_direction::resolver_min)
		return eye_angle;
	const auto& st = record.m_state[direction].m_animstate;
	const float limit = direction == resolver_direction::resolver_max ? st.aim_yaw_max : st.aim_yaw_min;
	const float offset = limit * record.m_yaw_modifier * SIMULATED_OFFSET_SCALE;
	return math::normalize_float(eye_angle + (std::isfinite(offset) ? offset : 0.f));
}

// default <-> flip allapotgep (eredeti): az eye yaw ugrasa modot valt, 1.1 mp utan vissza default-ra
void resolver::yaw_resolve(const lag_record_t* record, const lag_record_t* previous)
{
	if (!record || record->m_shot || (previous && previous->m_shot))
		return;
	auto& log = player_log::get_log(record->m_index);
	// az eredeti default <-> flip allapotgep: +-30 fokos eye-yaw ugras (vagy >170) valt modot, 1.1 mp utan vissza default-ra
	const auto delta = !previous ? 0.f : math::normalize_float(record->m_eye_angles.y - previous->m_eye_angles.y);
	const auto use_nonflip = delta < -30.f;
	const auto use_flip = delta > 30.f;
	const auto previous_mode = log.m_current_mode;
	if ((log.m_current_mode == resolver_mode::resolver_flip && use_nonflip) || (log.m_current_mode == resolver_mode::resolver_default && use_flip) || std::abs(delta) > 170.f)
		log.m_current_mode = static_cast<resolver_mode>(!static_cast<int>(log.m_current_mode));
	const int server_tick = interfaces::client_state() ? interfaces::client_state()->get_last_server_tick() : 0;
	if (previous_mode != log.m_current_mode)
		log.m_last_flip_tick = server_tick;
	if (server_tick - log.m_last_flip_tick > time_to_ticks(1.1f))
		log.m_current_mode = resolver_mode::resolver_default;
}

void resolver::post_animate(C_CSPlayer* player, lag_record_t* record)
{
	if (!player || !record)
		return;
	const auto log = &player_log::get_log(player->EntIndex());
	if (three_way_only())
		for (auto& mode : log->m_mode)
			for (auto& side : mode.m_side)
				if (side.m_current_dir > resolver_direction::resolver_max)
				{
					side.m_current_dir = resolver_direction::resolver_networked;
					log->m_unknown_shot = log->m_unknown = true;
				}
	if (!player->is_enemy() || player->get_player_info().fakeplayer)
		log->m_mode[resolver_mode::resolver_shot].m_side = log->m_mode[resolver_mode::resolver_default].m_side = log->m_mode[resolver_mode::resolver_flip].m_side = {};
	record->m_resolver_mode = record->m_shot ? resolver_mode::resolver_shot : log->m_current_mode;
	record->m_resolver_side = log->m_current_side;
	decide(player, record, log);
	if (!record->m_shot)
	{
		if (std::abs(record->m_eye_angles.x) >= 60.f)
			log->m_last_unusual_pitch = interfaces::globals()->curtime;
		else
			log->m_last_zero_pitch = interfaces::globals()->curtime;
	}
	// ismeretlen lovesi irany: ugyanaz, amit a default slot hasznal
	auto& cur = log->m_mode[log->m_current_mode].m_side[log->m_current_side].m_current_dir;
	if (log->m_unknown_shot && cur > resolver_direction::resolver_networked)
		log->m_mode[resolver_mode::resolver_shot].m_side[log->m_current_side].m_current_dir = cur;
}

// ============================================================================
// loves utan: talalat / miss elemzes, brute
// ============================================================================

namespace
{
	// Osszesito (ugyanaz, mint az eredeti-alap verzioban): minden 10. lovesnel hit / resolver miss / egyeb miss
	int stat_hit = 0, stat_resolver_miss = 0, stat_other_miss = 0;
	int pair_fire_nomatch = 0, pair_hurt_nomatch = 0, pair_stale = 0;   // parositasi anomaliak (a kezi lovesek is ide szamitanak)
	int impact_tick = 0, impact_count = 0;   // bullet_impact csoportositas (azonos tickben erkezo becsapodasok = egy lovedek)
	// a dontes fajtajanak (by) es a jitternek az eredmenye, a program indulasa ota (nem nullazodik): ebbol lehet a kuszobeket validalni
	int how_hit[HOW_JIT + 1] = {}, how_miss[HOW_JIT + 1] = {}, jit_hit[3] = {}, jit_miss[3] = {};
	// a meres hibaja szerint (0: <5%, 1: 5-10%, 2: 10-15%, 3: >=15%) a talalat / miss: ebbol lehet az err-kuszobot hangolni
	int err_hit[4] = {}, err_miss[4] = {};
	void stat_how(const bool hit, const int how, const int jit, const int err = -1)
	{
		if (err >= 0 && (how == HOW_MOVE || how == HOW_MOVE2 || how == HOW_STAND))
			(hit ? err_hit : err_miss)[err < 5 ? 0 : err < 10 ? 1 : err < 15 ? 2 : 3]++;
		(hit ? how_hit : how_miss)[std::clamp(how, 0, static_cast<int>(HOW_JIT))]++;
		(hit ? jit_hit : jit_miss)[std::clamp(jit, 0, 2)]++;
	}

	void state_log(const int idx, const int bit, const bool on)
	{
		_u(nm, bit == ST_DEF ? _w("defensive (tickbase shift)") : bit == ST_INC ? _w("inconsistent record") : bit == ST_JFAST ? _w("fast jitter") : bit == ST_JSLOW ? _w("slow jitter") : _w("distrust (3 misses)"));
		_u(st, on ? _w("ON") : _w("OFF"));
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), xorstr_("[fatality] "));
		util::print_dev_console(true, Color(255, 255, 255, 255), xorstr_("[state] player %d: %s %s\n"), idx, nm.c_str(), st.c_str());
	}

	void stat_report()
	{
		if (stat_hit + stat_resolver_miss + stat_other_miss < 10)
			return;
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), xorstr_("[fatality] "));
		util::print_dev_console(true, Color(255, 255, 255, 255), xorstr_("[stat] hit %d, resolver miss %d, other miss %d\n"), stat_hit, stat_resolver_miss, stat_other_miss);
		stat_hit = stat_resolver_miss = stat_other_miss = 0;
		{
			const auto nci = interfaces::engine()->GetNetChannelInfo();
			const int rtt_ms = nci ? static_cast<int>((nci->GetLatency(FLOW_INCOMING) + nci->GetLatency(FLOW_OUTGOING)) * 1000.f) : -1;
			interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), xorstr_("[fatality] "));
			util::print_dev_console(true, Color(255, 255, 255, 255), xorstr_("[stat] records %d, inconsistent: nonfinite %d / range %d / time %d, avg lag %.1f, max lag %d, rtt %d ms\n"),
				rec_total, rec_fault[0], rec_fault[1], rec_fault[2], rec_total ? static_cast<float>(rec_lag_sum) / rec_total : 0.f, rec_lag_max, rtt_ms);
		}
		aimbot_helpers::seed_report();
		std::string line;
		for (int h = 1; h <= HOW_JIT; ++h)
		{
			if (!how_hit[h] && !how_miss[h]) continue;
			_u(nm, how_name(h));
			line += nm + " " + std::to_string(how_hit[h]) + "/" + std::to_string(how_miss[h]) + "  ";
		}
		for (int j = 0; j < 3; ++j)
		{
			_u(jn, jit_name(j));
			line += "jit-" + jn + " " + std::to_string(jit_hit[j]) + "/" + std::to_string(jit_miss[j]) + "  ";
		}
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), xorstr_("[fatality] "));
		util::print_dev_console(true, Color(255, 255, 255, 255), xorstr_("[stat] by (hit/miss): %s\n"), line.c_str());
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), xorstr_("[fatality] "));
		util::print_dev_console(true, Color(255, 255, 255, 255), xorstr_("[stat] measure error (hit/miss): <5%% %d/%d, 5-10%% %d/%d, 10-15%% %d/%d, >=15%% %d/%d\n"), err_hit[0], err_miss[0], err_hit[1], err_miss[1], err_hit[2], err_miss[2], err_hit[3], err_miss[3]);
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), xorstr_("[fatality] "));
		util::print_dev_console(true, Color(255, 255, 255, 255), xorstr_("[stat] jitter-pred ok/bad: fast %d/%d slow %d/%d | pairing: fire-unmatched %d, hurt-unmatched %d, stale-shots %d\n"), jp_ok[JIT_FAST], jp_bad[JIT_FAST], jp_ok[JIT_SLOW], jp_bad[JIT_SLOW], pair_fire_nomatch, pair_hurt_nomatch, pair_stale);
	}
}

namespace
{
	// a rekordot a szerver lag compensationje nem ugy tesztelte, ahogy mi: tickbase shift (defensive, a visszalepo simtime torli a
	// tortenetet) vagy breaking lc (teleport). Az ilyen miss nem az irany hibaja.
	// A breaking_lc() lag compensation nelkuli szerveren (cl_lagcompensation / cl_predict 0) MINDEN rekordra igaz: ott nem szamit,
	// kulonben azokon a szervereken a resolver soha nem tanulna.
	bool lc_record(const resolver::shot_t& s)
	{
		return s.record.m_tickbase_shift || (s.record.m_shot_info.breaking_lc && ConVar::cl_lagcompensation && ConVar::cl_predict);
	}

	// safe pontra lott loves (a pont minden / a nem-roll iranyokra talal): a talalat / miss nem mond semmit az iranyrol
	bool says_direction(const resolver::shot_t& s)
	{
		return s.safety < penetration::safety_no_roll;
	}
}

void resolver::calc_missed_shots(shot_t* shot)
{
	const auto log = &player_log::get_log(shot->enemy_index);
	if (shot->record.m_dormant)
	{
		if (shot->hurt)
		{
			const auto sound_player = sound_esp::get_sound_player(shot->enemy_index);
			sound_player->last_update_tick = interfaces::client_state()->get_last_server_tick();
			sound_player->updated = true;
			log->m_dormant_misses = 0;
		}
		else
		{
			log->m_dormant_misses++;
			interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), xorstr_("[fatality] "));
			util::print_dev_console(true, Color(255, 255, 255, 255), xorstr_("miss due to dormant aimbot\n"));
		}
		return;
	}
	if (shot->hurt && globals::nospread && shot->hitinfo.hitgroup == HITGROUP_HEAD && !shot->record.m_shot)
		log->nospread.m_pitch_cycle = 0;

	const auto player = globals::get_player(shot->enemy_index);
	auto& t = track_of(shot->enemy_index);
	const int server_tick = interfaces::client_state() ? interfaces::client_state()->get_last_server_tick() : 0;
	const auto& dec = t.dec[shot->record.m_server_tick & 63];
	const bool have_dec = dec.tick == shot->record.m_server_tick;   // a lovesi rekordnal hozott dontes (nem a mostani allapot)

	if (shot->hurt)
	{
		log->m_shots = 0;
		log->m_unknown_misses = 0;
		t.consecutive_misses = 0;
		t.lc_misses = 0;
		if (says_direction(*shot) && !shot->record.m_tickbase_shift)   // safe pont / defensive rekord: a talalat nem mond iranyt
			stats_credit(shot->enemy_index, shot->record, true, shot->hitinfo.hitgroup == HITGROUP_HEAD ? 1.f : .5f, server_tick);   // fejtalalat erosebb bizonyitek
		_(fatality_h, "FATALITY ");
		_(hit_fmt, "resolver hit (dir %s, by %s, err %d/%d, why %s, lag %d, spd %d, hg %d, duck %d, side %d, jit %s)\n");
		_u(dir_text, resolver_dir_name(shot->record.m_shot_dir));
		_u(by_text, how_name(have_dec ? dec.how : HOW_NONE));
		_u(why_text, why_name(have_dec ? dec.why : WHY_OK));
		_u(jit_text, jit_name(have_dec ? dec.jit : JIT_NONE));
		interfaces::cvar()->ConsoleColorPrintf(Color(90, 235, 90, 255), fatality_h.c_str());
		// hg: 1 fej, 2 mell, 3 has, 4-5 kar, 6-7 lab
		util::print_dev_console(true, Color(255, 255, 255, 255), hit_fmt.c_str(), dir_text.c_str(), by_text.c_str(), have_dec ? dec.err : -1, have_dec ? dec.margin : -1, why_text.c_str(), shot->record.m_lagamt, static_cast<int>(shot->record.m_velocity.Length2D()), static_cast<int>(shot->hitinfo.hitgroup), static_cast<int>(shot->record.m_duckamt * 100.f), static_cast<int>(shot->record.m_resolver_side), jit_text.c_str());
		++stat_hit;
		aimbot_helpers::seed_outcome(shot->cmdnum, true);
		if (have_dec) stat_how(true, dec.how, dec.jit, dec.err);
		stat_report();
		return;
	}
	if (shot->hit && player && player->get_alive() && player->get_player_info().fakeplayer)
	{
		// BOT (csgo bot): a resolver rajuk ki van kapcsolva (nincs desync, nincs dontes), ezert a miss nem a resolver hibaja - nem buntetjuk, nem tanulunk belole
		++stat_other_miss;
		_(fatality_b, "FATALITY ");
		_(bot_fmt, "miss on bot (resolver off, not counted; lag %d, spd %d, duck %d, shots %d)\n");
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), fatality_b.c_str());
		util::print_dev_console(true, Color(255, 255, 255, 255), bot_fmt.c_str(), shot->record.m_lagamt, static_cast<int>(shot->record.m_velocity.Length2D()), static_cast<int>(shot->record.m_duckamt * 100.f), log->m_shots);
		stat_report();
		return;
	}
	if (shot->hit && player && player->get_alive() && have_dec && dec.why == WHY_INCONSISTENT)
	{
		// ertelmetlen (konzisztencia-hibas) rekord: a miss nem az irany hibaja
		++stat_other_miss;
		_(fatality_i, "FATALITY ");
		_(inc_fmt, "miss due to inconsistent record (lag %d, spd %d)\n");
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), fatality_i.c_str());
		util::print_dev_console(true, Color(255, 255, 255, 255), inc_fmt.c_str(), shot->record.m_lagamt, static_cast<int>(shot->record.m_velocity.Length2D()));
		stat_report();
		return;
	}
	if (shot->hit && player && player->get_alive() && lc_record(*shot))
	{
		// defensive (tickbase-shiftelt) / breaking lc rekord: a miss nem az irany hibaja, nem buntetjuk a resolvert
		// (a safety / baim eszkalacio viszont lepjen: a kovetkezo loves ellenuk biztonsagosabb pontra menjen)
		log->m_shots++;
		++stat_other_miss;
		_(fatality_d, "FATALITY ");
		_(def_fmt, "miss due to %s record (lag %d, spd %d, bt %d)\n");
		_(def_shift, "defensive");
		_(def_break, "breaking lc");
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), fatality_d.c_str());
		util::print_dev_console(true, Color(255, 255, 255, 255), def_fmt.c_str(), shot->record.m_tickbase_shift ? def_shift.c_str() : def_break.c_str(),
			shot->record.m_lagamt, static_cast<int>(shot->record.m_velocity.Length2D()), shot->record.m_shot_info.backtrack_ticks);
		stat_report();
		return;
	}
	if (shot->hit && player && player->get_alive())
	{
		if (shot->record.m_unknown)
			log->m_unknown_misses++;
		log->m_shots++;
		t.miss_dir = static_cast<int>(shot->record.m_shot_dir);
		t.miss_tick = server_tick;
		for (auto& a : t.ev) for (auto& x : a) x = 0.f;   // miss: a gyujtott bizonyitek ervenytelen, ujrakezdjuk
		if (!shot->record.m_unknown && says_direction(*shot)) stats_credit(shot->enemy_index, shot->record, false, 1.f, server_tick);   // ismeretlen simtime / safe pont: a miss nem biztos, hogy az iranyon mult

		// resolver miss: a loves eltalalta a hitboxot, de nem sebzett -> rossz szog / rossz irany
		_(fatality_r, "FATALITY ");
		_(miss_fmt, "miss due to resolver (dir %s, mode %s, shots %d, by %s, err %d/%d, why %s, lag %d, spd %d, duck %d, side %d, jit %s)\n");
		_(miss_unknown_fmt, "miss due to resolver (dir %s, mode %s, shots %d, by %s, err %d/%d, why %s, lag %d, spd %d, duck %d, side %d, jit %s, unknown simtime)\n");
		// a _w() titkositott szoveget ad vissza: _u()-val kell visszafejteni
		_u(dir_text, resolver_dir_name(shot->record.m_shot_dir));
		_u(mode_text, resolver_mode_name(shot->record.m_resolver_mode));
		_u(by_text, how_name(have_dec ? dec.how : HOW_NONE));
		_u(why_text, why_name(have_dec ? dec.why : WHY_OK));
		_u(jit_text, jit_name(have_dec ? dec.jit : JIT_NONE));
		interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), fatality_r.c_str());
		util::print_dev_console(true, Color(255, 255, 255, 255), shot->record.m_unknown ? miss_unknown_fmt.c_str() : miss_fmt.c_str(),
			dir_text.c_str(), mode_text.c_str(), log->m_shots, by_text.c_str(), have_dec ? dec.err : -1, have_dec ? dec.margin : -1, why_text.c_str(), shot->record.m_lagamt, static_cast<int>(shot->record.m_velocity.Length2D()), static_cast<int>(shot->record.m_duckamt * 100.f), static_cast<int>(shot->record.m_resolver_side), jit_text.c_str());
	}
	if (shot->hit)
	{
		if (have_dec) stat_how(false, dec.how, dec.jit, dec.err);
		++stat_resolver_miss;
		stat_report();
		return;
	}
	++stat_other_miss;
	log->m_shots_spread++;
	_(fatality, "FATALITY ");
	_(missed, "miss due to spread\n");
	_(missed2, "miss due to server correction\n");
	_(missed3, "miss due to extrapolation\n");
	_(missed3_2, "miss due to anti-exploit\n");
	interfaces::cvar()->ConsoleColorPrintf(Color(235, 5, 90, 255), fatality.c_str());
	if (shot->hit_extrapolation)
		util::print_dev_console(true, Color(255, 255, 255, 255), (!ConVar::cl_lagcompensation || !ConVar::cl_predict) ? missed3_2.c_str() : missed3.c_str());
	else if (shot->hit_originally)
		util::print_dev_console(true, Color(255, 255, 255, 255), missed2.c_str());
	else
	{
		util::print_dev_console(true, Color(255, 255, 255, 255), missed.c_str());
		aimbot_helpers::seed_outcome(shot->cmdnum, false);   // tiszta spread miss
	}
	stat_report();
}

// Brute: minden lovesnel (nem csak missnel) megnezzuk, melyik szimulalt irannyal lett volna a loves talalat.
//  - miss (a loves eltalalta a hitboxot, de nem sebzett): azok az iranyok, amikkel a sugar talalt volna, a blacklistre kerulnek;
//    az uj irany a MEGLEVOTOL szogben legtavolabbi, nem tiltott jelolt (a 3 utas iranyok elonyben)
//  - talalat (nem "legit" celpontnal): a blacklistre kerul minden irany, amelyik nem ugyanazt a hitgroup-ot adta; a legkozelebbi marad
void resolver::get_brute_angle(shot_t* shot)
{
	if (!local_player || !local_player->get_alive() || !local_weapon || shot->record.m_dormant)
		return;
	// defensive / breaking lc rekord: a talalatbol nem tanulunk (a shiftelt animacio nem hiteles), az ELSO missbol sem (a sugar egy rekordon
	// ment, amit a szerver nem igy tesztelt, a tiltas a jo iranyt is kivenne). A MASODIK egymas utani ilyen missnel viszont mar fut a brute:
	// kulonben egy folyton defensive-ezo ellenfelen a rossz oldal orokre megmaradna.
	auto& tl = track_of(shot->enemy_index);
	const auto lc = lc_record(*shot);
	if (lc && (shot->hurt || !shot->hit))
		return;
	if (lc && ++tl.lc_misses < 2)
		return;
	if (lc)
		tl.lc_misses = 0;
	const auto player = globals::get_player(shot->enemy_index);
	if (!player || !player->get_alive())
		return;
	const auto hdr = player->get_model_ptr();
	const auto studio_hdr = hdr ? hdr->m_pStudioHdr : nullptr;
	const auto hitbox_set = studio_hdr ? studio_hdr->pHitboxSet(player->get_hitbox_set()) : nullptr;
	const auto hitbox = hitbox_set ? hitbox_set->pHitbox(HITBOX_HEAD) : nullptr;
	if (!hitbox)
		return;

	const auto log = &player_log::get_log(shot->enemy_index);
	auto& t = track_of(shot->enemy_index);
	if (!lc && !shot->hurt && shot->hit && ++t.consecutive_misses >= 3)   // 3 egymas utani miss: 3 mp-ig csak a brute dolgozik
	{
		t.distrust_until = (interfaces::client_state() ? interfaces::client_state()->get_last_server_tick() : 0) + time_to_ticks(3.f);
		t.consecutive_misses = 0;
	}
	const auto last = dir_end();
	if (three_way_only())
		for (auto& mode : log->m_mode)
			for (auto& side : mode.m_side)
				if (side.m_current_dir > resolver_direction::resolver_max)
				{
					side.m_current_dir = resolver_direction::resolver_networked;
					log->m_unknown_shot = log->m_unknown = true;
				}

	const auto use_front = shot->record.m_shot_info.extrapolated && !log->record.empty() && !log->record.back().m_dormant;
	const auto rec = use_front ? &log->record.back() : &shot->record;
	if (use_front)
		rec->setup_matrices();
	const auto state = shot->record.m_shot_dir;
	const auto mode = rec->m_shot ? resolver_mode::resolver_shot : shot->record.m_resolver_mode;
	const auto side = shot->record.m_resolver_side;
	auto& slot = log->m_mode[mode].m_side[side];
	const auto legit = std::abs(shot->record.m_eye_angles.x) < 60.f && (shot->record.m_lagamt < 4 || shot->record.m_lagamt > 18) && !shot->record.m_shot && log->m_unknown;

	Vector shot_dir{};
	math::angle_vectors(math::calc_angle(shot->shotpos, shot->hitpos), &shot_dir);
	const auto end = shot->hitpos + shot_dir * 15.f;

	// a fej helye a `d` irany szerint, es hogy ez a lovesi irany fejehez kepest hany fokkal tavolabb van a tengelyen
	const auto head_pos = [&](const resolver_direction d) { const auto& m = rec->m_state[d].m_matrix[hitbox->bone]; return Vector(m[0][3], m[1][3], m[2][3]); };
	const auto shot_head_yaw = math::calc_angle(rec->m_origin, head_pos(state)).y;
	const auto yaw_dist = [&](const resolver_direction d) { return std::abs(math::normalize_float(math::calc_angle(rec->m_origin, head_pos(d)).y - shot_head_yaw)); };
	// a lovesi sugar `d` iranynal mekkorat sebezne es melyik hitgroup-ban (a sugar vegpontja: a talalat helye mogott 15 egyseg)
	const auto ray = [&](const resolver_direction d, int& hitgroup, Vector& point)
		{
			aimbot::aimpoint_t aimpoint{};
			aimpoint.hitbox = -2;
			aimpoint.point = end;
			auto damage = 0;
			can_hit(local_player, penetration::pen_data(rec, d, false, nullptr, &shot->weapon_data), shot->shotpos, &aimpoint, damage, true);
			hitgroup = aimpoint.hitgroup;
			point = aimpoint.point;
			return damage;
		};

	if (!shot->hurt)
	{
		enum_array<resolver_direction, bool, resolver_direction::resolver_direction_max> fresh = {};
		for (auto i = resolver_direction::resolver_networked; i < last; i++)
		{
			int hg; Vector pt;
			if (ray(i, hg, pt) > 1)
				fresh[i] = slot.m_blacklist[i] = true;
		}
		if (shot->hit)
		{
			// uj jelolt: a 3 utas iranyok (kozep / bal / jobb) elonyben, kulonben a szogben legtavolabbi nem tiltott irany
			auto best_dir = resolver_direction::resolver_invalid, best_three = resolver_direction::resolver_invalid;
			auto best = -FLT_MAX, best3 = -FLT_MAX;
			for (auto i = resolver_direction::resolver_networked; i < last; i++)
			{
				if (slot.m_blacklist[i])
					continue;
				const auto diff = yaw_dist(i);
				if (diff > best) { best = diff; best_dir = i; }
				const auto three = i == resolver_direction::resolver_zero || i == resolver_direction::resolver_min || i == resolver_direction::resolver_max;
				if (three && diff > best3) { best3 = diff; best_three = i; }
			}
			if (best_three != resolver_direction::resolver_invalid)
			{
				// ha a tapasztalat egyertelmuen egy MASIK, nem tiltott 3 utas jeloltet preferal, azt valasztjuk
				const auto pst = stance_of(shot->record);
				const auto& sts = stats[std::clamp(shot->enemy_index, 0, MAX_PLAYERS)];
				if (sts.n(pst) >= 3.f)
				{
					auto pick = resolver_direction::resolver_invalid;
					auto pp = -1.f;
					for (const auto c : CAND)
						if (!slot.m_blacklist[c] && sts.post(pst, cand_index(c)) > pp) { pp = sts.post(pst, cand_index(c)); pick = c; }
					if (pick != resolver_direction::resolver_invalid && pick != best_three && cand_index(best_three) >= 0 && pp - sts.post(pst, cand_index(best_three)) >= .2f)
						best_three = pick;
				}
				best_dir = best_three;
			}
			if (best_dir != resolver_direction::resolver_invalid)
				slot.m_current_dir = best_dir;
			else
			{
				// minden jelolt tiltott: vissza az alapra, es a pitch ciklust is leptetjuk (nospread)
				slot.m_current_dir = resolver_direction::resolver_networked;
				if (log->nospread.m_can_fake && log->nospread.m_pitch_cycle % 2 == shot->record.m_pitch_cycle % 2)
					log->nospread.m_pitch_cycle++;
				if (globals::nospread)
					fresh = {};
				else if (fresh[resolver_direction::resolver_networked])
				{
					auto far_diff = -FLT_MAX;
					for (auto i = resolver_direction::resolver_networked; i < last; i++)
						if (!fresh[i] && yaw_dist(i) > far_diff) { far_diff = yaw_dist(i); slot.m_current_dir = i; }
				}
				slot.m_blacklist = fresh;
			}
		}
	}
	else if (!legit)
	{
		enum_array<resolver_direction, bool, resolver_direction::resolver_direction_max> fresh = {};
		enum_array<resolver_direction, float, resolver_direction::resolver_direction_max> hit_dist{};
		hit_dist.fill(FLT_MAX);
		for (auto i = resolver_direction::resolver_networked; i < last; i++)
		{
			int hg; Vector pt;
			const auto damage = ray(i, hg, pt);
			if (damage < 1 || hg != shot->hitinfo.hitgroup)
				fresh[i] = slot.m_blacklist[i] = true;
			else
				hit_dist[i] = pt.Dist(get_closest_hitpos(*shot, pt));
		}
		auto all_banned = true, banned_but_hit = false;
		const auto prev_valid = state >= resolver_direction::resolver_networked && state < resolver_direction::resolver_direction_max;
		auto closest = FLT_MAX;
		for (auto i = resolver_direction::resolver_networked; i < last; i++)
		{
			if (!slot.m_blacklist[i]) all_banned = false;
			if (slot.m_blacklist[i] && hit_dist[i] != FLT_MAX) banned_but_hit = true;
			if (hit_dist[i] < closest && prev_valid && hit_dist[state] > 0.1f) { slot.m_current_dir = i; closest = hit_dist[i]; }
		}
		if (all_banned || banned_but_hit)
			slot.m_blacklist = fresh;
	}

	if (slot.m_current_dir != state || shot->hurt)
		(mode == resolver_mode::resolver_shot ? log->m_unknown_shot : log->m_unknown) = false;

	// ha az ismeretlen oldal miatt mellementunk, a masik mod slotja a MASIK iranyt kapja (flip <-> default)
	if (log->m_unknown && mode != resolver_mode::resolver_shot && slot.m_current_dir != state && state != resolver_direction::resolver_networked)
	{
		const auto cur = slot.m_current_dir;
		auto& other = log->m_mode[static_cast<resolver_mode>((static_cast<int>(mode) + 1) % 2)].m_side[side].m_current_dir;
		const auto minus = cur == resolver_direction::resolver_min_min || cur == resolver_direction::resolver_min_extra;
		const auto roll = cur == resolver_direction::resolver_min_min || cur == resolver_direction::resolver_max_max || cur == resolver_direction::resolver_min_extra || cur == resolver_direction::resolver_max_extra;
		if (roll)
			other = minus ? resolver_direction::resolver_max_max : resolver_direction::resolver_min_min;
		else
			other = cur == resolver_direction::resolver_min ? resolver_direction::resolver_max : resolver_direction::resolver_min;
	}
}

// ============================================================================
// vezetekek (valtozatlan): extrapolacio, fal-eszleles, loves-eventek, loves <-> talalat parositas
// ============================================================================

bool resolver::extrapolate_record(int ticks, lag_record_t& outrecord, const bool simple)
{
	if (!ticks)
	{
		outrecord.setup_matrices();
		return true;
	}
	const auto player = globals::get_player(outrecord.m_index);
	if (!player || !player->get_alive() || !player->get_anim_state())
		return false;
	if (simple && player_log::get_log(outrecord.m_index).record.empty())   // a log.record.back() ures logon nem ervenyes
		return false;
	const auto backup_lby = player->get_lby();
	const auto backup_layers = player->get_anim_layers();
	const auto backup_state = *player->get_anim_state();
	const auto backup_poses = player->get_pose_params();
	const auto backup_angle = player->get_abs_rotation();
	const auto backup_abs_origin = player->get_abs_origin();
	const auto backup_flags = player->get_flags();
	const auto backup_groundentity = player->get_ground_entity();
	const auto backup_move_type = player->get_move_type();
	const auto backup_velocity = player->get_velocity();
	const auto backup_ducking = player->get_ducking();
	const auto backup_ducked = player->get_ducked();       // a szimulacio ezeket is irja
	const auto backup_duck_amt = player->get_duck_amt();
	outrecord.m_velocity = outrecord.m_calculated_velocity;
	player->get_velocity().z = outrecord.m_calculated_velocity.z;
	auto new_previous = std::make_unique<lag_record_t>();
	*new_previous = outrecord;
	new_previous->m_extrapolated = true;
	auto& log = player_log::get_log(outrecord.m_index);
	if (simple)
	{
		process_move_changes_t backup_pm{};
		backup_pm.store(player);
		const auto original_record = log.record.back();
		const auto p1 = log.record.size() > 1 ? &log.record[log.record.size() - 2] : nullptr;
		const auto p2 = log.record.size() > 2 ? &log.record[log.record.size() - 3] : nullptr;
		int prev_buttons = 0;
		Vector predicted_vel_change{}, record_vel_change{};
		if (p1 && p2)
		{
			const auto p1_vel_change = (p1->m_calculated_velocity - p2->m_calculated_velocity) / p1->m_lagamt;
			record_vel_change = (original_record.m_calculated_velocity - p1->m_calculated_velocity) / original_record.m_lagamt;
			predicted_vel_change = record_vel_change - p1_vel_change;
		}
		const auto speed = original_record.m_velocity.Length2D();
		CUserCmd cmd{};
		for (auto i = 0; i < ticks; i++)
		{
			QAngle predicted_vel_change_ang;
			math::vector_angles(player->get_velocity() + predicted_vel_change, predicted_vel_change_ang);
			cmd.viewangles.y = predicted_vel_change_ang.y;
			cmd.viewangles.x = 0;
			cmd.forwardmove = speed > 5.f ? 450.f : (i % 2 ? 1.01f : -1.01f);
			cmd.sidemove = 0.f;
			if (original_record.m_duckamt > 0.f)
				cmd.buttons |= IN_DUCK;
			else
				cmd.buttons &= ~IN_DUCK;
			if (i == 0)
			{
				if (player->get_duck_amt() > 0.f)
					player->get_ducking() = true;
				else
					player->get_ducking() = false;
				if (player->get_duck_amt() == 1.f)
				{
					player->get_ducked() = true;
					player->get_ducking() = false;
				}
				else
					player->get_ducked() = false;
				prev_buttons = cmd.buttons;
				if (!(player->get_flags() & FL_ONGROUND))
					prev_buttons |= IN_JUMP;
			}
			if (!(player->get_flags() & FL_ONGROUND))
			{
				QAngle vel_ang;
				math::vector_angles(player->get_velocity(), vel_ang);
				if (fabsf(math::normalize_float(vel_ang.y - predicted_vel_change_ang.y)) > 20.f)
				{
					cmd.forwardmove = 0.f;
					cmd.sidemove = fabsf(vel_ang.y - predicted_vel_change_ang.y) > 0.f ? 450.f : -450.f;
				}
			}
			else if (p1 && speed < p1->m_velocity.Length2D() - 5.f * original_record.m_lagamt || speed < 5.f)
			{
				CMoveData data = interfaces::game_movement()->setup_move(player, &cmd);
				aimbot_helpers::stop_to_speed(1.01f, &data, player);
				cmd.forwardmove = data.m_flForwardMove;
				cmd.sidemove = data.m_flSideMove;
			}
			else if (p1 && speed < p1->m_velocity.Length2D() + 5.f * original_record.m_lagamt && speed > 5.f)
			{
				CMoveData data = interfaces::game_movement()->setup_move(player, &cmd);
				aimbot_helpers::stop_to_speed((player->get_velocity() + predicted_vel_change).Length2D(), &data, player);
				cmd.forwardmove = data.m_flForwardMove;
				cmd.sidemove = data.m_flSideMove;
			}
			CMoveData data = interfaces::game_movement()->setup_move(player, &cmd);
			data.m_nOldButtons = prev_buttons;
			const auto ret = interfaces::game_movement()->process_movement(player, &data);
			prev_buttons = data.m_nButtons;
			ret.restore(player);
			if (p1)
			{
				if (!(p1->m_flags & FL_ONGROUND) && !(original_record.m_flags & FL_ONGROUND) && player->get_flags() & FL_ONGROUND)
					cmd.buttons |= IN_JUMP;
				else
					cmd.buttons &= ~IN_JUMP;
			}
			player->set_abs_origin(data.m_vecAbsOrigin);
			player->get_velocity() = data.m_vecVelocity;
			if (i == ticks - 1)
				outrecord.m_origin = data.m_vecAbsOrigin;
		}
		backup_pm.restore(player);
		player->set_abs_origin(backup_abs_origin);
		player->get_flags() = backup_flags;
		player->get_ground_entity() = backup_groundentity;
		player->get_move_type() = backup_move_type;
		player->get_velocity() = backup_velocity;
		player->get_ducking() = backup_ducking;
		player->get_ducked() = backup_ducked;
		player->get_duck_amt() = backup_duck_amt;
		return true;
	}
	new_previous->m_velocity = outrecord.m_calculated_velocity;
	outrecord.m_simtime += interfaces::globals()->interval_per_tick * ticks;
	outrecord.m_lagamt = ticks;
	animations::update_player_animations(&outrecord, player, new_previous.get());
	player->get_lby() = backup_lby;
	player->get_anim_layers() = backup_layers;
	*player->get_anim_state() = backup_state;
	player->get_pose_params() = backup_poses;
	player->set_abs_angles(backup_angle);
	player->get_velocity() = backup_velocity;
	for (auto& state : outrecord.m_state)
		state.m_setup_tick = -1;
	outrecord.setup_matrices(resolver_direction::resolver_invalid, true);
	/*for ( auto j = resolver_direction::resolver_networked; j < resolver_direction::resolver_direction_max; j++ )
	{
		if ( j == resolver_direction::resolver_min || j == resolver_direction::resolver_max )
		{
			aimbot_helpers::draw_debug_hitboxes( player, outrecord.matrix( j ), -1, interfaces::globals()->interval_per_tick * 2, Color::Blue( 100 ) );
		}
		if ( j == resolver_direction::resolver_min_min || j == resolver_direction::resolver_max_max )
		{
			aimbot_helpers::draw_debug_hitboxes( player, outrecord.matrix( j ), -1, interfaces::globals()->interval_per_tick * 2, Color::Green( 100 ) );
		}
		if ( j == resolver_direction::resolver_min_extra )
		{
			aimbot_helpers::draw_debug_hitboxes( player, outrecord.matrix( j ), -1, interfaces::globals()->interval_per_tick * 2, Color::Red( 100 ) );
		}
	}*/
	return true;
}

void resolver::wall_detect(lag_record_t* record)
{
	auto& log = player_log::get_log(record->m_index);
	const auto should_change_desync = !record->m_shot && log.m_unknown && !record->m_did_wall_detect && record->m_lagamt >= 1;
	const auto weapon = local_weapon;
	if (!weapon || !weapon->is_gun())
		return;
	const auto player = globals::get_player(record->m_index);
	if (!player)
		return;
	const auto hdr = player->get_model_ptr();
	if (!hdr)
		return;
	const auto studio_hdr = hdr->m_pStudioHdr;
	if (!studio_hdr)
		return;
	const auto hitbox_set = studio_hdr->pHitboxSet(player->get_hitbox_set());
	if (!hitbox_set)
		return;
	const auto hitbox = hitbox_set->pHitbox(HITBOX_HEAD);
	if (!hitbox)
		return;
	record->m_did_wall_detect = true;
	auto get_rotated_pos = [](Vector start, const float rotation, const float distance)
		{
			const auto rad = DEG2RAD(rotation);
			start.x += cos(rad) * distance;
			start.y += sin(rad) * distance;
			return start;
		};
	const auto eye_pos = record->m_origin + Vector(0.f, 0.f, 60.f);
	const auto target_position = current_eye;
	const auto target_angle = math::calc_angle(eye_pos, target_position);
	const auto weapon_info = interfaces::weapon_system()->GetWpnData(WEAPON_AWP);
	const auto local_pos_left = get_rotated_pos(eye_pos, math::normalize_float(target_angle.y - 90.f), 25.f);
	const auto local_pos_right = get_rotated_pos(eye_pos, math::normalize_float(target_angle.y + 90.f), 25.f);
	const auto local_half_pos_left = get_rotated_pos(eye_pos, math::normalize_float(target_angle.y - 90.f), 12.f);
	const auto local_half_pos_right = get_rotated_pos(eye_pos, math::normalize_float(target_angle.y + 90.f), 12.f);
	const auto enemy_pos_left = get_rotated_pos(target_position, math::normalize_float(target_angle.y - 90.f), 25.f);
	const auto enemy_pos_right = get_rotated_pos(target_position, math::normalize_float(target_angle.y + 90.f), 25.f);
	const auto compare = [&player, &weapon_info](const Vector& from_left, const Vector& from_right, const Vector& left, const Vector& right, const bool check = false) -> int
		{
			auto pen_weapon = *weapon_info;
			if (!check)
				pen_weapon.idamage = 200;
			aimbot::aimpoint_t aimpoint_left{};
			aimpoint_left.point = left;
			can_hit(player, penetration::pen_data({}, {}, {}, {}, &pen_weapon), from_left, &aimpoint_left, aimpoint_left.damage);
			if (check)
				return aimpoint_left.damage > 0;
			aimbot::aimpoint_t aimpoint_right{};
			aimpoint_right.point = right;
			can_hit(player, penetration::pen_data({}, {}, {}, {}, &pen_weapon), from_right, &aimpoint_right, aimpoint_right.damage);
			if (!aimpoint_left.damage && aimpoint_right.damage)
				return 1;
			if (!aimpoint_right.damage && aimpoint_left.damage)
				return 2;
			return 0;
		};
	auto goal_dir = -1;
	if (const auto res = compare(local_pos_left, local_pos_right, enemy_pos_left, enemy_pos_right); res && !compare(eye_pos, eye_pos, res == 1 ? enemy_pos_left : enemy_pos_right, enemy_pos_right, true))
	{
		goal_dir = res == 1 ? 1 : 2;
	}
	// keresztezett ag: a bal oldali sugar celja itt az enemy_pos_right, a jobbe az enemy_pos_left -> az ellenorzo sugar a BLOKKOLT cel fele megy
	// (az elozo ag fordito: res == 1 ? enemy_pos_left : enemy_pos_right). Visszaallitas: WALL_DETECT_CROSS_FIX 0
#ifndef WALL_DETECT_CROSS_FIX
#define WALL_DETECT_CROSS_FIX 1
#endif
	else if (const auto res = compare(local_pos_left, local_pos_right, enemy_pos_right, enemy_pos_left); res && !compare(eye_pos, eye_pos, WALL_DETECT_CROSS_FIX ? (res == 1 ? enemy_pos_right : enemy_pos_left) : (res == 1 ? enemy_pos_left : enemy_pos_right), enemy_pos_right, true))
	{
		goal_dir = res == 1 ? 1 : 2;
	}
	if (goal_dir != -1 && compare(goal_dir == 1 ? local_half_pos_left : local_half_pos_right, target_position, target_position, target_position, true))
	{
		goal_dir = -1;
	}
	if (goal_dir == -1)
		return;
	log.m_wall_detect_ang = math::normalize_float(target_angle.y + (goal_dir == 1 ? -90.f : 90.f));
	auto closest_state = resolver_direction::resolver_invalid;
	if (should_change_desync)
	{
		record->setup_matrices();
		auto closest_angle = FLT_MAX;
		for (auto i = resolver_direction::resolver_networked; i < resolver_direction::resolver_max_extra; i++)
		{
			auto& state = record->m_state[i];
			const auto pos = Vector(state.m_matrix[hitbox->bone][0][3], state.m_matrix[hitbox->bone][1][3], state.m_matrix[hitbox->bone][2][3]);
			const auto angle = math::calc_angle(record->m_origin, pos);
			const auto diff = fabsf(math::normalize_float(angle.y - log.m_wall_detect_ang));
			if (diff < closest_angle)
			{
				closest_angle = diff;
				closest_state = i;
			}
		}
	}
	log.m_current_side = goal_dir == 1 ? resolver_side::resolver_left : resolver_side::resolver_right;
	if (closest_state != resolver_direction::resolver_invalid)
		log.m_mode[log.m_current_mode].m_side[log.m_current_side].m_current_dir = closest_state;
}

void resolver::on_createmove()
{
	if (!local_player || !local_player->get_alive())
		return;

	if (tickbase::force_choke)
		return;
	std::vector<std::shared_ptr<detail::call_queue::queue_element>> calls;
	static Vector last_eyepos = {};
	const auto eyepos = local_player->get_eye_pos();
	for (const auto player : interfaces::entity_list()->get_players())
	{
		auto& log = player_log::get_log(player->EntIndex());
		if (player->IsDormant() || !player->is_enemy() || log.record.empty() || player->get_player_info().fakeplayer || !log.is_hittable)
			continue;
		auto& newest = log.record.back();
		if (fabsf(eyepos.Length() - last_eyepos.Length()) > 2.f)
			newest.m_did_wall_detect = false;
		if (newest.m_did_wall_detect)
			continue;
		wall_detect(&newest);
	}
	last_eyepos = eyepos;
}

void resolver::add_shot(shot_t& shot)
{
	shots.emplace_back(shot);
}

void resolver::update_missed_shots(const ClientFrameStage_t& stage)
{
	if (stage != FRAME_NET_UPDATE_END)
		return;
	auto it = shots.begin();
	while (it != shots.end())
	{
		const auto shot = *it;
		if (shot.tick + time_to_ticks(1.f) < interfaces::globals()->tickcount || shot.tick - 10 > interfaces::globals()->tickcount)
		{
			++pair_stale;   // soha el nem sult / nem parositott lovedek
			it = shots.erase(it);
		}
		else
		{
			++it;
		}
	}
	auto it2 = current_shots.begin();
	while (it2 != current_shots.end())
	{
		const auto shot = *it2;
		if (shot.tick + time_to_ticks(1.f) < interfaces::globals()->tickcount || shot.tick - 10 > interfaces::globals()->tickcount)
		{
			it2 = current_shots.erase(it2);
		}
		else
		{
			++it2;
		}
	}
}

void resolver::hurt_listener(IGameEvent* game_event, record_shot_info_t& shot_info)
{
	const auto attacker = interfaces::engine()->GetPlayerForUserID(game_event->GetInt("attacker"));
	const auto victim = interfaces::engine()->GetPlayerForUserID(game_event->GetInt("userid"));
	const auto hitgroup = game_event->GetInt("hitgroup");
	const auto damage = game_event->GetInt("dmg_health");
	if (attacker != interfaces::engine()->GetLocalPlayer())
		return;
	if (victim == interfaces::engine()->GetLocalPlayer())
		return;
	const auto player = globals::get_player(victim);
	if (!player || !player->is_enemy())
		return;
	if (unapproved_shots.empty())
	{
		++pair_hurt_nomatch;
		return;
	}
	// a player_hurt a sajat bullet_impact-ja UTAN jon: a legutobbi, meg nem sebzo lovest parositjuk (egy korabbi, mellement lovest nem)
	for (auto it = unapproved_shots.rbegin(); it != unapproved_shots.rend(); ++it)
	{
		auto& shot = *it;
		if (!shot.hurt && shot.enemy_index == victim)
		{
			shot.hurt = true;
			shot.hitinfo.victim = victim;
			shot.hitinfo.hitgroup = hitgroup;
			shot.hitinfo.damage = damage;
			shot_info = shot.record.m_shot_info;
			return;
		}
	}
	++pair_hurt_nomatch;   // nem talalt lovest ehhez a sebzeshez
}

resolver::shot_t* resolver::closest_shot(int tickcount)
{
	// A varhato lovesi tickhez legkozelebbi lovest valasztjuk; egyenlo tavolsagnal (+-1 tick) a legregebbit (FIFO: gyors egymas utani
	// lovesek - pl. doubletap - sorrendje igy megmarad). Egy elavult, soha el nem sult lovest igy nem az uj esemeny kapja meg.
	shot_t* closest_shot = nullptr;
	for (auto& shot : shots)
		if (std::abs(shot.tick - tickcount) <= time_to_ticks(1.f) && (!closest_shot || std::abs(shot.tick - tickcount) < std::abs(closest_shot->tick - tickcount) - 1))   // csak ervenyes idoablakon belul
			closest_shot = &shot;
	return closest_shot;
}

bool resolver::record_shot(IGameEvent* game_event)
{
	const auto userid = interfaces::engine()->GetPlayerForUserID(game_event->GetInt("userid"));
	const auto player = globals::get_player(userid);
	if (player != local_player)
		return false;
	const auto shot = closest_shot(interfaces::globals()->tickcount - time_to_ticks(interfaces::engine()->GetNetChannelInfo()->GetLatency(FLOW_OUTGOING)));
	if (!shot)
	{
		++pair_fire_nomatch;
		return false;
	}
	current_shots.push_front(*shot);
	// a kivalasztott lovest toroljuk (nem feltetlenul az elso; a deque nem folytonos, ezert iteratorral keressuk)
	shots.erase(std::find_if(shots.begin(), shots.end(), [&](const shot_t& s) { return &s == shot; }));
	current_hitposes.clear();
	return true;
}

void resolver::listener(IGameEvent* game_event)
{
	if (!strcmp(game_event->GetName(), "weapon_fire"))
	{
		if (record_shot(game_event))
			impact_tick = impact_count = 0;   // uj lovesi csoport
		return;
	}
	if (current_shots.empty())
		return;
	const auto userid = interfaces::engine()->GetPlayerForUserID(game_event->GetInt("userid"));
	const auto player = globals::get_player(userid);
	if (!player || player != local_player)
		return;
	const Vector pos(game_event->GetFloat("x"), game_event->GetFloat("y"), game_event->GetFloat("z"));
	const auto shot = &current_shots[0];
	if (impact_tick == interfaces::globals()->tickcount)
		impact_count++;
	else
	{
		current_hitposes.clear();
		impact_count = 0;
	}
	if (impact_count && !unapproved_shots.empty())
		unapproved_shots.pop_back();   // ugyanannak a lovesnek az elozo (azonos tickes) bejegyzese a LEGUTOLSO; a front masik loveshez tartozhat
	current_hitposes.push_back(pos);
	shot->hitposes = current_hitposes;
	unapproved_shots.emplace_back(*shot);
	impact_tick = interfaces::globals()->tickcount;
}

Vector resolver::get_closest_hitpos(const shot_t& shot, const Vector& pos)
{
	Vector closest = {};
	auto last_dist = FLT_MAX;
	for (auto& hitpos : shot.hitposes)
	{
		const auto dist = hitpos.Dist(pos);
		if (dist < last_dist)
		{
			last_dist = dist;
			closest = hitpos;
		}
	}
	return closest;
}

Vector resolver::get_closest_penetrationpos(const shot_t& shot, const Vector& pos)
{
	Vector closest = {};
	auto last_dist = FLT_MAX;
	for (auto& hitpos : shot.penetration_points)
	{
		const auto dist = hitpos.Dist(pos);
		if (dist < last_dist)
		{
			last_dist = dist;
			closest = hitpos;
		}
	}
	return closest;
}

void resolver::approve_shots(const ClientFrameStage_t& stage)
{
	if (stage != FRAME_NET_UPDATE_END)
		return;
	for (auto& shot : unapproved_shots)
	{
		if (shot.hitposes.empty())
			continue;
		auto end = shot.hitposes[shot.hitposes.size() - 1];
		if (vars::misc.impacts->get<bool>())
		{
			auto col2 = Color(vars::misc.impacts_color2->get<D3DCOLOR>());
			for (auto& point : shot.hitposes)
				interfaces::debug_overlay()->AddBoxOverlay(point, Vector(-1.25f, -1.25f, -1.25f), Vector(1.25f, 1.25f, 1.25f), QAngle(0, 0, 0), col2.r(), col2.g(), col2.b(), 180, 4);
		}
		if (local_player && local_player->get_alive() && prediction::get_pred_info(shot.cmdnum).sequence == shot.cmdnum)
		{
			auto new_origin = prediction::get_pred_info(shot.cmdnum).origin;
			shot.shotpos.x = new_origin.x;
			shot.shotpos.y = new_origin.y;
		}
		const auto angles = math::calc_angle(shot.shotpos, end);
		Vector direction{};
		math::angle_vectors(angles, &direction);
		if (shot.record.m_index == -1)
		{
			if (shot.hurt)
			{
				if (shot.penetration_points.empty())
					continue;
				shot.hitpos = get_closest_hitpos(shot, shot.penetration_points[shot.penetration_points.size() - 1]);
			}
			Vector zerovec = {};
			lua::api.callback(FNV1A("on_shot_registered"), [&](lua::state& state)
				{
					state.create_table();
					state.set_field(XOR_STR("manual"), true);
					state.set_field(XOR_STR("secure"), false);
					state.set_field(XOR_STR("very_secure"), false);
					state.set_field(XOR_STR("result"), shot.hurt ? XOR_STR("hit") : XOR_STR("miss"));
					state.set_field(XOR_STR("target"), -1);
					state.set_field(XOR_STR("tick"), shot.tick);
					state.set_field(XOR_STR("backtrack"), 0);
					state.set_field(XOR_STR("hitchance"), -1);
					state.set_field(XOR_STR("client_hitgroup"), -1);
					state.set_field(XOR_STR("client_damage"), -1);
					state.set_field(XOR_STR("server_hitgroup"), shot.hitinfo.hitgroup);
					state.set_field(XOR_STR("server_damage"), shot.hitinfo.damage);
					state.create_user_object<decltype(shot.shotpos)>(XOR_STR("vec3"), &shot.shotpos);
					state.set_field(XOR_STR("shotpos"));
					state.create_user_object<decltype(zerovec)>(XOR_STR("vec3"), &zerovec);
					state.set_field(XOR_STR("client_hitpos"));
					state.create_user_object<decltype(shot.hitpos)>(XOR_STR("vec3"), shot.hurt ? &shot.hitpos : &zerovec);
					state.set_field(XOR_STR("server_hitpos"));
					state.create_table();
					{
						auto index = 1;
						for (auto cur : shot.penetration_points)
						{
							state.create_user_object<decltype(cur)>(XOR_STR("vec3"), &cur);
							state.set_i(index++);
						}
					}
					state.set_field(XOR_STR("client_impacts"));
					state.create_table();
					{
						auto index = 1;
						for (auto cur : shot.hitposes)
						{
							state.create_user_object<decltype(cur)>(XOR_STR("vec3"), &cur);
							state.set_i(index++);
						}
					}
					state.set_field(XOR_STR("server_impacts"));
					return 1;
				});
			if (shot.hurt)
			{
				const auto player = globals::get_player(shot.hitinfo.victim);
				if (player)
				{
					add_hit(hitmarker::hitmarker_t(interfaces::globals()->realtime, shot.hitinfo.victim, shot.hitinfo.damage, shot.hitinfo.hitgroup, shot.hitpos));
					if (vars::visuals.beams.local.enabled->get<bool>() && vars::visuals.beams.enabled->get<bool>())
						add_local_beam(beams::impact_info_t(interfaces::globals()->curtime, shot.shotpos, end, interfaces::engine()->GetLocalPlayer(), Color(vars::visuals.beams.local.color->get<D3DCOLOR>())));
					continue;
				}
			}
			if (vars::visuals.beams.local.enabled->get<bool>() && vars::visuals.beams.enabled->get<bool>())
				add_local_beam(beams::impact_info_t(interfaces::globals()->curtime, shot.shotpos, end, interfaces::engine()->GetLocalPlayer(), Color(vars::visuals.beams.local.color->get<D3DCOLOR>())));
			continue;
		}
		auto hitpos = get_closest_hitpos(shot, shot.hitgroup != -1 ? shot.hitpos : shot.record.m_origin);
		auto player = globals::get_player(shot.enemy_index);
		if (vars::visuals.chams.enemy.shot_record.type->get<int>() && player)
			chams::add_ghost(player, &shot.record);
		if (!player)
		{
			shot.hitpos = hitpos;
			if (shot.hurt)
			{
				add_hit(hitmarker::hitmarker_t(interfaces::globals()->realtime, shot.hitinfo.victim, shot.hitinfo.damage, shot.hitinfo.hitgroup, hitpos));
				if (vars::visuals.beams.local.enabled->get<bool>() && vars::visuals.beams.enabled->get<bool>() && !beams::beam_exists(local_player, interfaces::globals()->curtime))
					add_local_beam(beams::impact_info_t(interfaces::globals()->curtime, shot.shotpos, end, interfaces::engine()->GetLocalPlayer(), Color(vars::visuals.beams.local.color->get<D3DCOLOR>())));
			}
			else if (vars::visuals.beams.local.enabled->get<bool>() && vars::visuals.beams.enabled->get<bool>())
				add_local_beam(beams::impact_info_t(interfaces::globals()->curtime, shot.shotpos, end, interfaces::engine()->GetLocalPlayer(), Color(vars::visuals.beams.local.color->get<D3DCOLOR>())));
			continue;
		}
		if (!local_player || !local_player->get_alive() || !local_weapon)
			continue;
		shot.hitpos = shot.hitposes[shot.hitposes.size() - 1] + direction * 1000.f;
		auto& log = player_log::get_log(shot.enemy_index);
		auto data = penetration::pen_data(&shot.record, shot.record.m_shot_dir, false, nullptr, &shot.weapon_data);
		if (shot.record.m_shot_info.extrapolated && !log.record.empty() && !log.record.back().m_dormant)
		{
			data = penetration::pen_data(&log.record.back(), shot.record.m_shot_dir, false, nullptr, &shot.weapon_data);
		}
		aimbot::aimpoint_t aimpoint;
		aimpoint.hitbox = -1;
		aimpoint.point = end;
		auto damage = 0;
		auto new_data = data;
		if (can_hit(local_player, new_data, shot.shotpos, &aimpoint, damage, true))
		{
			hitpos = get_closest_hitpos(shot, aimpoint.point);
			shot.hitpos = hitpos;
			shot.hit = true;
			shot.hit_originally = true;
		}
		const auto deltavec = Vector(shot.original_shotpos.x - shot.shotpos.x, shot.original_shotpos.y - shot.shotpos.y, 0);
		const auto corrected_pos = fabsf(deltavec.x) >= 0.001f || fabsf(deltavec.y) >= 0.001f;
		if (corrected_pos)
		{
			auto damage2 = 0;
			shot.hit_originally = can_hit(local_player, data, shot.original_shotpos, &aimpoint, damage2, true);
		}
		if (shot.record.m_shot_info.extrapolated)
		{
			auto damage2 = 0;
			shot.hit_extrapolation = can_hit(local_player, penetration::pen_data(&shot.record, shot.record.m_shot_dir, false, nullptr, &shot.weapon_data), shot.shotpos, &aimpoint, damage2, true);
		}
		if (vars::visuals.beams.local.enabled->get<bool>() && vars::visuals.beams.enabled->get<bool>())
			add_local_beam(beams::impact_info_t(interfaces::globals()->curtime, shot.shotpos, end, interfaces::engine()->GetLocalPlayer(), Color(vars::visuals.beams.local.color->get<D3DCOLOR>())));
		if (shot.hurt)
			add_hit(hitmarker::hitmarker_t(interfaces::globals()->realtime, shot.hitinfo.victim, shot.hitinfo.damage, shot.hitinfo.hitgroup, hitpos));
		if (shot.hitgroup == -1)
			continue;
		Vector zerovec = {};
		lua::api.callback(FNV1A("on_shot_registered"), [&](lua::state& state)
			{
				state.create_table();
				state.set_field(XOR_STR("manual"), shot.hitgroup == -1);
				state.set_field(XOR_STR("secure"), shot.safety >= penetration::safety_no_roll);
				state.set_field(XOR_STR("very_secure"), shot.safety >= penetration::safety_full);
				state.set_field(XOR_STR("result"), shot.hurt ? XOR_STR("hit") : shot.hit ? XOR_STR("resolve") : shot.hit_extrapolation ? (!ConVar::cl_lagcompensation || !ConVar::cl_predict) ? XOR_STR("anti-exploit") : XOR_STR("extrapolation") : shot.hit_originally ? XOR_STR("server correction") : XOR_STR("spread"));
				state.set_field(XOR_STR("target"), shot.enemy_index);
				state.set_field(XOR_STR("tick"), shot.tick);
				state.set_field(XOR_STR("backtrack"), shot.record.m_shot_info.backtrack_ticks);
				state.set_field(XOR_STR("hitchance"), shot.record.m_shot_info.hitchance);
				state.set_field(XOR_STR("client_hitgroup"), shot.hitgroup);
				state.set_field(XOR_STR("client_damage"), shot.damage);
				state.set_field(XOR_STR("server_hitgroup"), shot.hitinfo.hitgroup);
				state.set_field(XOR_STR("server_damage"), shot.hitinfo.damage);
				state.create_user_object<decltype(shot.shotpos)>(XOR_STR("vec3"), &shot.shotpos);
				state.set_field(XOR_STR("shotpos"));
				state.create_user_object<decltype(end)>(XOR_STR("vec3"), &end);
				state.set_field(XOR_STR("client_hitpos"));
				state.create_user_object<decltype(shot.hitpos)>(XOR_STR("vec3"), shot.hurt ? &shot.hitpos : &zerovec);
				state.set_field(XOR_STR("server_hitpos"));
				state.create_table();
				{
					auto index = 1;
					for (auto cur : shot.penetration_points)
					{
						state.create_user_object<decltype(cur)>(XOR_STR("vec3"), &cur);
						state.set_i(index++);
					}
				}
				state.set_field(XOR_STR("client_impacts"));
				state.create_table();
				{
					auto index = 1;
					for (auto cur : shot.hitposes)
					{
						state.create_user_object<decltype(cur)>(XOR_STR("vec3"), &cur);
						state.set_i(index++);
					}
				}
				state.set_field(XOR_STR("server_impacts"));
				return 1;
			});
		if (player->get_player_info().fakeplayer)
		{
			calc_missed_shots(&shot);
			continue;
		}
		if (vars::legit_enabled())
			continue;
		get_brute_angle(&shot);
		calc_missed_shots(&shot);
	}
	current_shots.clear();
	unapproved_shots.clear();
	current_hitposes.clear();
	impact_tick = impact_count = 0;   // a csoportosito allapot a lovesek eletciklusahoz kotott
}

void resolver::set_local_info()
{
	if (!local_player || !local_player->get_alive())
		return;

	last_origin_diff = local_player->get_origin() - last_origin;
	last_eye = local_player->get_eye_pos();
	last_origin = local_player->get_origin();
	current_eye = local_player->get_eye_pos();
}