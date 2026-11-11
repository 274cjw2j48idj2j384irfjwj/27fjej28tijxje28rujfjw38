#pragma once

namespace aimbot_helpers
{
	struct choked_shot_t
	{
		choked_shot_t( QAngle angles, resolver::shot_t shot )
		{
			this->manual = true;
			this->shot = shot;
			this->angles = angles;
			this->tickcount = -1;
		}
		choked_shot_t( QAngle angles, int tickcount, resolver::shot_t shot )
		{
			this->manual = false;
			this->shot = shot;
			this->angles = angles;
			this->tickcount = tickcount;
		}
		bool manual = false;
		QAngle angles{};
		int tickcount = -1;
		resolver::shot_t shot{};
	};

	void no_recoil( CUserCmd* cmd = globals::current_cmd );
	void no_visual_recoil( CViewSetup& v_view );
	bool autorevolver( C_WeaponCSBaseGun* weapon );
	void slide_stop( CUserCmd* cmd = globals::current_cmd );
	void stop_to_speed( float speed, CUserCmd* cmd = globals::current_cmd );
	void stop_to_speed( float speed, CMoveData* data, C_CSPlayer* player = local_player );
	void draw_debug_hitboxes( C_CSPlayer* player, matrix3x4_t* matrices, int hitbox, float duration, Color color = Color::Green() );
	void remove_spread( CUserCmd* cmd = globals::current_cmd );
	void manage_lagcomp();
	float get_lowest_inaccuracy( C_WeaponCSBaseGun* weapon );
	bool highest_accuracy( C_WeaponCSBaseGun* weapon, bool check_landing = false );
	void build_seed_table();
	std::tuple<float,float> calc_hc( std::vector<std::shared_ptr<intersection>>& intersections, QAngle vangles, lag_record_t& record );
	float calc_penhc( aimbot::final_target_t* target, const bool skip_full = false, const bool maximum = false );
	void check_corner_hitpoint( aimbot::final_target_t& target );
	bool get_current_autostop();
	bool should_autostop( const aimbot::final_target_t& final_target );
	float get_final_hitchance( C_WeaponCSBaseGun* weapon, const int index );
	bool check_hitchance( aimbot::final_target_t& final_target );
	bool check_max_hitchance( aimbot::final_target_t& final_target );

	// --- levegos loves / jumpscout ---
	bool airborne();                                   // egyseges "levegoben vagyunk" (az elorejelzett allapotbol)
	float jumpscout_threshold( C_WeaponCSBaseGun* weapon );
	bool jumpscout_ready( C_WeaponCSBaseGun* weapon );  // scout + jumpshot + levegoben + eleg pontos

	// --- pontos seed ellenorzes (az adott parancs random_seed-je) ---
	struct seed_pred_t
	{
		int cmdnum = -1;
		bool valid = false;
		bool ok[2] = { true, true };   // [0] kozvetlen elojel, [1] tukrozott elojel
	};
	seed_pred_t check_seed( aimbot::final_target_t& target, CUserCmd* cmd );
	void seed_outcome( int cmdnum, bool hit );       // resolver hivja: talalat / spread miss
	int seed_variant();                              // -1: meg nincs bizonyitek, 0/1: melyik elojel josol
	void seed_report();
	void air_note( int what );                       // levegos diagnosztika szamlalok
	void air_report();

	inline int tick_cocked = {};
	inline int tick_strip = {};
	inline std::vector<std::tuple<float, float, float>> precomputed_seeds = {};
	inline std::deque<seed_pred_t> seed_preds = {};
	inline int seed_stat[2][2][2] = {};          // [variant][elorejelzes ok][talalat]
	inline int air_cnt[8] = {};
};