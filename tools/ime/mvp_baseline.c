#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gui/pinyin.h>
#include <gui/protocol.h>

#define GUI_PINYIN_DICTIONARY_MAX_BYTES (128U * 1024U)
#define GUI_PINYIN_SYLLABLE_MAX 512U
#define GUI_PINYIN_SYLLABLE_MAX_BYTES 6U

typedef struct {
	const char *pinyin;
	const char *characters;
	size_t pinyin_bytes;
	size_t characters_bytes;
} gui_pinyin_syllable;

typedef struct {
	const char *pinyin;
	const char *phrase;
} gui_pinyin_phrase;

typedef struct {
	const char *pinyin;
	const char *characters;
} gui_pinyin_priority;

static const gui_pinyin_phrase gui_pinyin_phrases[] = {
	{ "nihao", "你好" },
	{ "nihaoma", "你好吗" },
	{ "nimenhao", "你们好" },
	{ "zaijian", "再见" },
	{ "xiexie", "谢谢" },
	{ "duibuqi", "对不起" },
	{ "meiguanxi", "没关系" },
	{ "qingwen", "请问" },
	{ "zhongguo", "中国" },
	{ "zhongguoren", "中国人" },
	{ "zhongguohua", "中国话" },
	{ "zhongwen", "中文" },
	{ "zhonghuarenmingongheguo", "中华人民共和国" },
	{ "xi'an", "西安" },
	{ "beijing", "北京" },
	{ "shanghai", "上海" },
	{ "shenzhen", "深圳" },
	{ "guangzhou", "广州" },
	{ "tianjin", "天津" },
	{ "nanjing", "南京" },
	{ "hangzhou", "杭州" },
	{ "chengdu", "成都" },
	{ "wuhan", "武汉" },
	{ "chongqing", "重庆" },
	{ "haerbin", "哈尔滨" },
	{ "wo", "我" },
	{ "woai", "我爱" },
	{ "woaini", "我爱你" },
	{ "woaizhongguo", "我爱中国" },
	{ "woxiangni", "我想你" },
	{ "women", "我们" },
	{ "nimen", "你们" },
	{ "tamen", "他们" },
	{ "pengyou", "朋友" },
	{ "jia", "家" },
	{ "jiating", "家庭" },
	{ "gongzuo", "工作" },
	{ "gongsi", "公司" },
	{ "shijie", "世界" },
	{ "shijian", "时间" },
	{ "xuexi", "学习" },
	{ "xuesheng", "学生" },
	{ "laoshi", "老师" },
	{ "xiansheng", "先生" },
	{ "nvsheng", "女生" },
	{ "dianhua", "电话" },
	{ "shouji", "手机" },
	{ "diannao", "电脑" },
	{ "wangluo", "网络" },
	{ "wangzhan", "网站" },
	{ "liulanqi", "浏览器" },
	{ "shurufa", "输入法" },
	{ "pinyin", "拼音" },
	{ "hanzi", "汉字" },
	{ "tianqi", "天气" },
	{ "jintian", "今天" },
	{ "zuotian", "昨天" },
	{ "mingtian", "明天" },
	{ "xianzai", "现在" },
	{ "zaoshang", "早上" },
	{ "wanan", "晚安" },
	{ "zaoan", "早安" },
	{ "chifan", "吃饭" },
	{ "shuijiao", "睡觉" },
	{ "kaixin", "开心" },
	{ "gaoxing", "高兴" },
	{ "xihuan", "喜欢" },
	{ "yihou", "以后" },
	{ "yiqian", "以前" },
	{ "shangke", "上课" },
	{ "xiake", "下课" },
	{ "xuexiao", "学校" },
	{ "daxue", "大学" },
	{ "gongyuan", "公园" },
	{ "yiyuan", "医院" },
	{ "feiji", "飞机" },
	{ "huoche", "火车" },
	{ "qiche", "汽车" },
	{ "zuche", "租车" },
	{ "gongjiao", "公交" },
	{ "didi", "滴滴" },
	{ "shangdian", "商店" },
	{ "chaoshi", "超市" },
	{ "maimai", "买卖" },
	{ "duoshao", "多少" },
	{ "shenme", "什么" },
	{ "weishenme", "为什么" },
	{ "zenme", "怎么" },
	{ "zenmeyang", "怎么样" },
	{ "keyi", "可以" },
	{ "meiyou", "没有" },
	{ "yidian", "一点" },
	{ "yixia", "一下" },
	{ "yiyang", "一样" },
	{ "zhidao", "知道" },
	{ "mingbai", "明白" },
	{ "xiexieni", "谢谢你" },
	{ "qingni", "请你" },
	{ "bukeqi", "不客气" },
	{ "dianying", "电影" },
	{ "yinyue", "音乐" },
	{ "yundong", "运动" },
	{ "yundonghui", "运动会" },
	{ "zuoyou", "左右" },
	{ "shangxia", "上下" },
	{ "zuobian", "左边" },
	{ "youbian", "右边" },
	{ "qianmian", "前面" },
	{ "houmian", "后面" },
	{ "yiqilai", "一起来" },
	{ "jiayou", "加油" },
	{ "zhongqiu", "中秋" },
	{ "xinnian", "新年" },
	{ "shengri", "生日" },
	{ "shengrikuaile", "生日快乐" },
	{ "yisheng", "医生" },
	{ "gongchengshi", "工程师" },
	{ "chengxuyuan", "程序员" },
	{ "kaifa", "开发" },
	{ "ruanjian", "软件" },
	{ "yingjian", "硬件" },
	{ "jisuanji", "计算机" },
	{ "hulianwang", "互联网" },
	{ "fuwuqi", "服务器" },
	{ "wangye", "网页" },
	{ "liulan", "浏览" },
	{ "xiazai", "下载" },
	{ "shangchuan", "上传" },
	{ "dakai", "打开" },
	{ "guanbi", "关闭" },
	{ "baocun", "保存" },
	{ "shanchu", "删除" },
	{ "sousuo", "搜索" },
	{ "shezhi", "设置" },
	{ "wenjian", "文件" },
	{ "wenjianjia", "文件夹" },
	{ "tupian", "图片" },
	{ "shipin", "视频" },
	{ "zhuomian", "桌面" },
	{ "chuangkou", "窗口" },
	{ "zhongduan", "终端" },
	{ "xitong", "系统" },
	{ "fankui", "反馈" },
	{ "wenti", "问题" },
	{ "jiejue", "解决" },
	{ "qingchu", "清楚" },
	{ "zhongyao", "重要" },
	{ "gongneng", "功能" },
	{ "fangfa", "方法" },
	{ "shiyong", "使用" },
	{ "bangzhu", "帮助" },
	{ "xuewen", "学问" },
	{ "mingzi", "名字" },
	{ "xingming", "姓名" },
	{ "dizhi", "地址" },
	{ "youxiang", "邮箱" },
	{ "yonghu", "用户" },
	{ "mima", "密码" },
	{ "zhanghao", "账号" },
	{ "denglu", "登录" },
	{ "tuichu", "退出" },
	{ "zhongxin", "中心" },
	{ "guanggao", "广告" },
	{ "gongkai", "公开" },
	{ "yinsi", "隐私" },
	{ "anquan", "安全" },
	{ "shuju", "数据" },
	{ "shijian", "实践" },
	{ "zhongxin", "重新" },
	{ "chenggong", "成功" },
	{ "shibai", "失败" },
	{ "kaishi", "开始" },
	{ "jieshu", "结束" },
	{ "jixu", "继续" },
	{ "tingzhi", "停止" },
	{ "huanying", "欢迎" },
	{ "huanyinglai", "欢迎来" },
	{ "yongyuan", "永远" },
	{ "jiankang", "健康" },
	{ "kuaile", "快乐" },
	{ "xingfu", "幸福" },
	{ "haochi", "好吃" },
	{ "haowan", "好玩" },
	{ "haokan", "好看" },
	{ "haoting", "好听" },
	{ "haoyun", "好运" },
	{ "zhongguorenmin", "中国人民" },
};

static const gui_pinyin_priority gui_pinyin_priorities[] = {
	{ "a", "啊阿" }, { "ai", "爱哎" }, { "an", "安" },
	{ "bei", "北" }, { "bu", "不" }, { "chang", "长" },
	{ "cheng", "成" }, { "chi", "吃" }, { "dian", "点" },
	{ "guo", "国" }, { "hao", "好" }, { "he", "和" },
	{ "hua", "话" }, { "jia", "家" }, { "jian", "见" },
	{ "jie", "界" }, { "jin", "今" }, { "ke", "可" },
	{ "lai", "来" }, { "le", "了" }, { "li", "里" }, { "lv", "绿" },
	{ "ma", "吗" }, { "mei", "没" }, { "ming", "明" },
	{ "ni", "你" }, { "nv", "女" }, { "ren", "人" }, { "shi", "是" },
	{ "shui", "水" }, { "tian", "天" }, { "wei", "为" },
	{ "wo", "我" }, { "xi", "西" }, { "xian", "先" },
	{ "xue", "学" }, { "yi", "一" }, { "you", "有" },
	{ "zai", "在" }, { "zhong", "中" }, { "zi", "子" },
};

struct gui_pinyin_engine {
	char dictionary[GUI_PINYIN_DICTIONARY_MAX_BYTES];
	size_t dictionary_bytes;
	gui_pinyin_syllable syllables[GUI_PINYIN_SYLLABLE_MAX];
	size_t syllable_count;
	char input[GUI_PINYIN_INPUT_MAX + 1];
	size_t input_bytes;
	char candidates[GUI_PINYIN_CANDIDATE_MAX][GUI_PINYIN_TEXT_MAX_BYTES];
	size_t candidate_count;
	size_t page_index;
	size_t selected_index;
};

static size_t gui_pinyin_utf8_length(const uint8_t *bytes, size_t remaining)
{
	uint8_t first;
	size_t length;

	if (remaining == 0)
		return 0;
	first = bytes[0];
	length = first < 0x80 ? 1 : first >= 0xc2 && first <= 0xdf ? 2 :
		 first >= 0xe0 && first <= 0xef ? 3 :
		 first >= 0xf0 && first <= 0xf4 ? 4 : 0;
	if (length == 0 || length > remaining)
		return 0;
	return length;
}

static const gui_pinyin_syllable *gui_pinyin_find_syllable(
	const gui_pinyin_engine *engine, const char *pinyin, size_t pinyin_bytes)
{
	size_t low = 0;
	size_t high = engine->syllable_count;

	while (low < high) {
		size_t middle = low + (high - low) / 2;
		const gui_pinyin_syllable *syllable = &engine->syllables[middle];
		size_t compare_bytes = pinyin_bytes < syllable->pinyin_bytes ?
			pinyin_bytes : syllable->pinyin_bytes;
		int order = memcmp(pinyin, syllable->pinyin, compare_bytes);

		if (order == 0 && pinyin_bytes != syllable->pinyin_bytes)
			order = pinyin_bytes < syllable->pinyin_bytes ? -1 : 1;
		if (order == 0)
			return syllable;
		if (order < 0)
			high = middle;
		else
			low = middle + 1;
	}
	return NULL;
}

static int gui_pinyin_parse_dictionary(gui_pinyin_engine *engine)
{
	size_t offset = 0;
	const char *previous = NULL;
	size_t previous_bytes = 0;

	while (offset < engine->dictionary_bytes) {
		char *line = engine->dictionary + offset;
		char *newline = memchr(line, '\n', engine->dictionary_bytes - offset);
		char *separator;
		char *characters;
		size_t line_bytes;
		size_t pinyin_bytes;
		size_t characters_bytes;
		gui_pinyin_syllable *syllable;

		if (newline == NULL || engine->syllable_count == GUI_PINYIN_SYLLABLE_MAX)
			return -1;
		line_bytes = (size_t)(newline - line);
		separator = memchr(line, '\t', line_bytes);
		if (separator == NULL)
			return -1;
		pinyin_bytes = (size_t)(separator - line);
		characters = separator + 1;
		characters_bytes = line_bytes - pinyin_bytes - 1;
		if (pinyin_bytes == 0 || pinyin_bytes > GUI_PINYIN_SYLLABLE_MAX_BYTES ||
		    characters_bytes == 0 || !gui_protocol_text_valid(characters, characters_bytes))
			return -1;
		for (size_t index = 0; index < pinyin_bytes; index++)
			if (line[index] < 'a' || line[index] > 'z')
				return -1;
		if (previous != NULL) {
			size_t compare_bytes = pinyin_bytes < previous_bytes ? pinyin_bytes : previous_bytes;
			int order = memcmp(line, previous, compare_bytes);

			if (order < 0 || (order == 0 && pinyin_bytes <= previous_bytes))
				return -1;
		}
		*separator = '\0';
		*newline = '\0';
		syllable = &engine->syllables[engine->syllable_count++];
		syllable->pinyin = line;
		syllable->pinyin_bytes = pinyin_bytes;
		syllable->characters = characters;
		syllable->characters_bytes = characters_bytes;
		previous = line;
		previous_bytes = pinyin_bytes;
		offset += line_bytes + 1;
	}
	return engine->syllable_count != 0 ? 0 : -1;
}

gui_pinyin_engine *gui_pinyin_engine_create(const char *dictionary_path)
{
	struct stat status;
	gui_pinyin_engine *engine;
	int descriptor;
	size_t offset = 0;

	if (dictionary_path == NULL || *dictionary_path == '\0') {
		errno = EINVAL;
		return NULL;
	}
	descriptor = open(dictionary_path, O_RDONLY);
	if (descriptor < 0)
		return NULL;
	if (fstat(descriptor, &status) < 0 || status.st_size <= 0 ||
	    status.st_size > GUI_PINYIN_DICTIONARY_MAX_BYTES) {
		close(descriptor);
		errno = EINVAL;
		return NULL;
	}
	engine = calloc(1, sizeof(*engine));
	if (engine == NULL) {
		close(descriptor);
		return NULL;
	}
	engine->dictionary_bytes = (size_t)status.st_size;
	while (offset < engine->dictionary_bytes) {
		ssize_t count = read(descriptor, engine->dictionary + offset,
			engine->dictionary_bytes - offset);

		if (count > 0) {
			offset += (size_t)count;
			continue;
		}
		if (count < 0 && errno == EINTR)
			continue;
		gui_pinyin_engine_destroy(engine);
		close(descriptor);
		errno = EIO;
		return NULL;
	}
	if (close(descriptor) < 0 || gui_pinyin_parse_dictionary(engine) < 0) {
		gui_pinyin_engine_destroy(engine);
		errno = EINVAL;
		return NULL;
	}
	return engine;
}

void gui_pinyin_engine_destroy(gui_pinyin_engine *engine)
{
	free(engine);
}

size_t gui_pinyin_engine_memory_bytes(void)
{
	return sizeof(gui_pinyin_engine);
}

static int gui_pinyin_add_candidate(gui_pinyin_engine *engine,
				    const char *text, size_t text_bytes)
{
	if (text == NULL || text_bytes == 0 ||
	    text_bytes >= GUI_PINYIN_TEXT_MAX_BYTES ||
	    !gui_protocol_text_valid(text, text_bytes))
		return 0;
	for (size_t index = 0; index < engine->candidate_count; index++)
		if (strlen(engine->candidates[index]) == text_bytes &&
		    memcmp(engine->candidates[index], text, text_bytes) == 0)
			return 0;
	if (engine->candidate_count == GUI_PINYIN_CANDIDATE_MAX)
		return 0;
	memcpy(engine->candidates[engine->candidate_count], text, text_bytes);
	engine->candidates[engine->candidate_count][text_bytes] = '\0';
	engine->candidate_count++;
	return 1;
}

static int gui_pinyin_segment_token(const gui_pinyin_engine *engine,
				    size_t input_offset, size_t token_bytes,
				    const gui_pinyin_syllable **segments,
				    size_t *segment_count)
{
	size_t offset = 0;

	while (offset < token_bytes) {
		const gui_pinyin_syllable *match = NULL;
		size_t match_bytes = 0;
		size_t remaining = token_bytes - offset;
		size_t maximum = remaining < GUI_PINYIN_SYLLABLE_MAX_BYTES ?
			remaining : GUI_PINYIN_SYLLABLE_MAX_BYTES;

		for (size_t length = maximum; length != 0; length--) {
			match = gui_pinyin_find_syllable(engine,
				engine->input + input_offset + offset, length);
			if (match != NULL) {
				match_bytes = length;
				break;
			}
		}
		if (match == NULL || *segment_count == GUI_PINYIN_INPUT_MAX)
			return 0;
		segments[(*segment_count)++] = match;
		offset += match_bytes;
	}
	return 1;
}

static size_t gui_pinyin_character_order(const gui_pinyin_syllable *syllable,
					 size_t index, size_t *next_offset)
{
	for (size_t priority_index = 0;
	     priority_index < sizeof(gui_pinyin_priorities) / sizeof(gui_pinyin_priorities[0]);
	     priority_index++) {
		const gui_pinyin_priority *priority = &gui_pinyin_priorities[priority_index];
		size_t name_bytes = strlen(priority->pinyin);
		const char *ordered = priority->characters;
		size_t ordered_bytes = strlen(ordered);
		size_t ordered_offset = 0;
		size_t priority_rank = 0;

		if (name_bytes != syllable->pinyin_bytes ||
		    memcmp(priority->pinyin, syllable->pinyin, name_bytes) != 0)
			continue;
		while (ordered_offset < ordered_bytes) {
			size_t character_bytes = gui_pinyin_utf8_length(
				(const uint8_t *)ordered + ordered_offset, ordered_bytes - ordered_offset);
			size_t source_offset = 0;

			if (character_bytes == 0)
				break;
			while (source_offset < syllable->characters_bytes) {
				size_t source_bytes = gui_pinyin_utf8_length(
					(const uint8_t *)syllable->characters + source_offset,
					syllable->characters_bytes - source_offset);

				if (source_bytes == character_bytes &&
				    memcmp(syllable->characters + source_offset,
					   ordered + ordered_offset, character_bytes) == 0) {
					if (priority_rank == index) {
						*next_offset = source_offset;
						return character_bytes;
					}
					priority_rank++;
					break;
				}
				source_offset += source_bytes;
			}
			ordered_offset += character_bytes;
		}
		if (index < priority_rank)
			return 0;
		index -= priority_rank;
		break;
	}
	{
		size_t source_offset = 0;
		size_t fallback_index = 0;

		while (source_offset < syllable->characters_bytes) {
			size_t character_bytes = gui_pinyin_utf8_length(
				(const uint8_t *)syllable->characters + source_offset,
				syllable->characters_bytes - source_offset);
			int prioritized = 0;

			for (size_t priority_index = 0;
			     priority_index < sizeof(gui_pinyin_priorities) / sizeof(gui_pinyin_priorities[0]);
			     priority_index++) {
				const gui_pinyin_priority *priority = &gui_pinyin_priorities[priority_index];
				size_t name_bytes = strlen(priority->pinyin);
				size_t ordered_offset = 0;
				size_t ordered_bytes = strlen(priority->characters);

				if (name_bytes != syllable->pinyin_bytes ||
				    memcmp(priority->pinyin, syllable->pinyin, name_bytes) != 0)
					continue;
				while (ordered_offset < ordered_bytes) {
					size_t ordered_char_bytes = gui_pinyin_utf8_length(
						(const uint8_t *)priority->characters + ordered_offset,
						ordered_bytes - ordered_offset);

					if (ordered_char_bytes == character_bytes &&
					    memcmp(priority->characters + ordered_offset,
						   syllable->characters + source_offset,
						   character_bytes) == 0) {
						prioritized = 1;
						break;
					}
					ordered_offset += ordered_char_bytes;
				}
				if (prioritized)
					break;
			}
			if (!prioritized) {
				if (fallback_index == index) {
					*next_offset = source_offset;
					return character_bytes;
				}
				fallback_index++;
			}
			source_offset += character_bytes;
		}
	}
	return 0;
}

static void gui_pinyin_build_candidates(gui_pinyin_engine *engine)
{
	const gui_pinyin_syllable *segments[GUI_PINYIN_INPUT_MAX];
	size_t segment_count = 0;
	size_t input_offset = 0;

	engine->candidate_count = 0;
	engine->page_index = 0;
	engine->selected_index = 0;
	for (size_t index = 0; index < sizeof(gui_pinyin_phrases) / sizeof(gui_pinyin_phrases[0]); index++) {
		const gui_pinyin_phrase *phrase = &gui_pinyin_phrases[index];
		if (strcmp(engine->input, phrase->pinyin) == 0)
			gui_pinyin_add_candidate(engine, phrase->phrase, strlen(phrase->phrase));
	}
	while (input_offset < engine->input_bytes) {
		size_t token_start = input_offset;

		while (input_offset < engine->input_bytes && engine->input[input_offset] != '\'')
			input_offset++;
		if (!gui_pinyin_segment_token(engine, token_start, input_offset - token_start,
					      segments, &segment_count))
			return;
		if (input_offset < engine->input_bytes) {
			input_offset++;
			if (input_offset == engine->input_bytes)
				return;
		}
	}
	if (segment_count == 0)
		return;
	{
		char beam[GUI_PINYIN_CANDIDATE_MAX][GUI_PINYIN_TEXT_MAX_BYTES] = { { 0 } };
		size_t beam_count = 1;

		for (size_t segment_index = 0; segment_index < segment_count; segment_index++) {
			char next[GUI_PINYIN_CANDIDATE_MAX][GUI_PINYIN_TEXT_MAX_BYTES] = { { 0 } };
			size_t next_count = 0;
			const gui_pinyin_syllable *syllable = segments[segment_index];

			for (size_t beam_index = 0; beam_index < beam_count &&
			     next_count < GUI_PINYIN_CANDIDATE_MAX; beam_index++) {
				for (size_t character_index = 0; next_count < GUI_PINYIN_CANDIDATE_MAX;
				     character_index++) {
					size_t character_offset = 0;
					size_t character_bytes = gui_pinyin_character_order(syllable,
						character_index, &character_offset);
					size_t prefix_bytes = strlen(beam[beam_index]);

					if (character_bytes == 0)
						break;
					if (prefix_bytes + character_bytes >= GUI_PINYIN_TEXT_MAX_BYTES)
						continue;
					memcpy(next[next_count], beam[beam_index], prefix_bytes);
					memcpy(next[next_count] + prefix_bytes,
						syllable->characters + character_offset, character_bytes);
					next[next_count][prefix_bytes + character_bytes] = '\0';
					next_count++;
				}
			}
			memcpy(beam, next, sizeof(beam));
			beam_count = next_count;
			if (beam_count == 0)
				return;
		}
		for (size_t index = 0; index < beam_count; index++)
			gui_pinyin_add_candidate(engine, beam[index], strlen(beam[index]));
	}
}

int gui_pinyin_engine_append(gui_pinyin_engine *engine, char input)
{
	if (engine == NULL ||
	    !((input >= 'a' && input <= 'z') || input == '\'') ||
	    engine->input_bytes == GUI_PINYIN_INPUT_MAX ||
	    (input == '\'' && (engine->input_bytes == 0 ||
	     engine->input[engine->input_bytes - 1] == '\'')))
		return 0;
	engine->input[engine->input_bytes++] = input;
	engine->input[engine->input_bytes] = '\0';
	gui_pinyin_build_candidates(engine);
	return 1;
}

int gui_pinyin_engine_backspace(gui_pinyin_engine *engine)
{
	if (engine == NULL || engine->input_bytes == 0)
		return 0;
	engine->input[--engine->input_bytes] = '\0';
	gui_pinyin_build_candidates(engine);
	return 1;
}

void gui_pinyin_engine_reset(gui_pinyin_engine *engine)
{
	if (engine == NULL)
		return;
	engine->input_bytes = 0;
	engine->input[0] = '\0';
	engine->candidate_count = 0;
	engine->page_index = 0;
	engine->selected_index = 0;
}

const char *gui_pinyin_engine_input(const gui_pinyin_engine *engine)
{
	return engine != NULL ? engine->input : "";
}

size_t gui_pinyin_engine_candidate_count(const gui_pinyin_engine *engine)
{
	return engine != NULL ? engine->candidate_count : 0;
}

size_t gui_pinyin_engine_page_index(const gui_pinyin_engine *engine)
{
	return engine != NULL ? engine->page_index : 0;
}

size_t gui_pinyin_engine_page_count(const gui_pinyin_engine *engine)
{
	return engine == NULL || engine->candidate_count == 0 ? 0 :
		(engine->candidate_count + GUI_PINYIN_PAGE_SIZE - 1) / GUI_PINYIN_PAGE_SIZE;
}

size_t gui_pinyin_engine_visible_count(const gui_pinyin_engine *engine)
{
	size_t remaining;

	if (engine == NULL || engine->page_index >= engine->candidate_count)
		return 0;
	remaining = engine->candidate_count - engine->page_index;
	return remaining < GUI_PINYIN_PAGE_SIZE ? remaining : GUI_PINYIN_PAGE_SIZE;
}

const char *gui_pinyin_engine_candidate(const gui_pinyin_engine *engine,
				       size_t visible_index)
{
	size_t index;

	if (engine == NULL || visible_index >= gui_pinyin_engine_visible_count(engine))
		return NULL;
	index = engine->page_index + visible_index;
	return engine->candidates[index];
}

int gui_pinyin_engine_select(gui_pinyin_engine *engine, size_t visible_index)
{
	if (engine == NULL || visible_index >= gui_pinyin_engine_visible_count(engine))
		return 0;
	engine->selected_index = engine->page_index + visible_index;
	return 1;
}

int gui_pinyin_engine_move_selection(gui_pinyin_engine *engine, int direction)
{
	size_t visible_count;

	if (engine == NULL || direction == 0 || engine->candidate_count == 0)
		return 0;
	visible_count = gui_pinyin_engine_visible_count(engine);
	if (direction < 0) {
		if (engine->selected_index > engine->page_index)
			engine->selected_index--;
		else if (engine->page_index > 0) {
			engine->page_index -= GUI_PINYIN_PAGE_SIZE;
			engine->selected_index = engine->page_index + GUI_PINYIN_PAGE_SIZE - 1;
		}
	} else {
		size_t last = engine->page_index + visible_count - 1;

		if (engine->selected_index < last)
			engine->selected_index++;
		else if (last + 1 < engine->candidate_count) {
			engine->page_index += GUI_PINYIN_PAGE_SIZE;
			engine->selected_index = engine->page_index;
		}
	}
	return 1;
}

int gui_pinyin_engine_page(gui_pinyin_engine *engine, int direction)
{
	size_t page_count;

	if (engine == NULL || direction == 0)
		return 0;
	page_count = gui_pinyin_engine_page_count(engine);
	if (direction < 0 && engine->page_index != 0) {
		engine->page_index -= GUI_PINYIN_PAGE_SIZE;
		engine->selected_index = engine->page_index;
		return 1;
	}
	if (direction > 0 && engine->page_index + GUI_PINYIN_PAGE_SIZE < engine->candidate_count &&
	    page_count > 1) {
		engine->page_index += GUI_PINYIN_PAGE_SIZE;
		engine->selected_index = engine->page_index;
		return 1;
	}
	return 0;
}

const char *gui_pinyin_engine_selected(const gui_pinyin_engine *engine)
{
	return engine != NULL && engine->selected_index < engine->candidate_count ?
		engine->candidates[engine->selected_index] : NULL;
}
