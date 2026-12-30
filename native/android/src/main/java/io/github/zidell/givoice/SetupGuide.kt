package io.github.zidell.givoice

import android.Manifest
import android.content.ActivityNotFoundException
import android.content.ComponentName
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.database.ContentObserver
import android.graphics.Color
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.provider.Settings
import android.view.View
import android.view.animation.Animation
import android.view.animation.TranslateAnimation
import android.view.inputmethod.InputMethodManager
import android.widget.*

internal class SetupGuide(private val activity: SettingsActivity, private val prefs: Preferences,
                          private val scroll: ScrollView, root: LinearLayout, private val menu: ListView) {
    private val imm = requireNotNull(activity.getSystemService(InputMethodManager::class.java))
    private val ime = ComponentName(activity, VoiceIme::class.java)
    private val accent = Color.rgb(20, 152, 132)
    private val gap = (12 * activity.resources.displayMetrics.density).toInt()
    private val progress = TextView(activity).apply { textSize = 15f }
    private val title = TextView(activity).apply {
        textSize = 22f
        setTextColor(accent)
        typeface = android.graphics.Typeface.create(typeface, 700, false)
        accessibilityLiveRegion = View.ACCESSIBILITY_LIVE_REGION_POLITE
        setPadding(0, gap, 0, gap)
    }
    private val detail = TextView(activity).apply {
        textSize = 16f
        setLineSpacing(0f, 1.15f)
        setPadding(0, 0, 0, gap)
    }
    private val action = Button(activity).apply {
        isAllCaps = false
        setTextColor(Color.WHITE)
        backgroundTintList = ColorStateList.valueOf(accent)
    }
    private val test = EditText(activity).apply {
        hint = "여기를 누르고 음성 입력 테스트"
        isSaveEnabled = false
    }
    private val returnButton = Button(activity).apply {
        isAllCaps = false
        setTextColor(accent)
        backgroundTintList = ColorStateList.valueOf(Color.rgb(225, 242, 238))
        setOnClickListener {
            android.app.AlertDialog.Builder(activity)
                .setTitle("일반 키보드에서 돌아오기 · 선택")
                .setMessage("일반 키보드 위의 마이크 버튼을 누르면 Givoice로 돌아옵니다. 녹음하려면 가운데 녹음 버튼을 누르세요. 키보드 전환 시 입력칸의 포커스를 복원하고, 전송 시 현재 입력 내용과 주변 버튼도 확인합니다.\n\n" +
                    "1. 접근성에서 ‘설치된 앱’ 또는 ‘다운로드한 앱’을 찾으세요.\n" +
                    "2. ‘Givoice 복귀’를 누르고 맨 위의 사용 스위치를 켜세요. 이미 켜져 있는데 연결되지 않으면 껐다 켜세요. 바로가기는 필요 없습니다.\n" +
                    "3. 화면 읽기와 조작에 관한 안내를 확인하고 동의할 때만 허용하세요.\n\n" +
                    "허용하지 않아도 음성 입력은 가능합니다.")
                .setNegativeButton("닫기", null)
                .setPositiveButton("접근성 설정 열기") { _, _ -> open(Intent(Settings.ACTION_ACCESSIBILITY_SETTINGS)) }
                .show()
        }
    }
    val service = SettingsSection(activity, "API 키 및 모델 설정", ::updateMenu)
    val keyboard = SettingsSection(activity, "권한 설정", ::updateMenu)
    val sound = SettingsSection(activity, "입력기 설정", ::updateMenu)
    val words = SettingsSection(activity, "단어 및 치환 설정", ::updateMenu)
    private val support = SettingsSection(activity, "오류 신고", ::updateMenu)
    private val sections = listOf(service, keyboard, sound, words, support)
    private val adapter = SettingsMenu(sections)
    private fun updateMenu() { adapter.notifyDataSetChanged() }
    private val checklist = LinearLayout(activity).apply { orientation = LinearLayout.VERTICAL }
    private val steps = listOf("서비스 키 저장", "마이크 허용", "키보드 활성화", "기본 키보드 선택")
    private val checks = steps.map {
        TextView(activity).apply {
            textSize = 15f
            setPadding(0, gap / 2, 0, gap / 2)
            checklist.addView(this)
        }
    }
    private val optional = TextView(activity).apply {
        text = "선택 사항"
        setTextColor(muted)
        setPadding(0, activity.px(28), 0, gap / 2)
    }
    fun addKeyboardOptions() {
        keyboard.body.addView(optional)
        keyboard.body.addView(returnButton)
    }
    private val allSettings = Button(activity).apply {
        text = "전체 설정 보기"
        setTextColor(accent)
        backgroundTintList = ColorStateList.valueOf(Color.rgb(225, 242, 238))
        setOnClickListener { navigate(MENU) }
    }
    private companion object {
        const val GUIDE = -2
        const val MENU = -1
    }
    var page = GUIDE
        private set
    private var menuFromGuide = false
    private val pages = scroll.parent as ViewAnimator
    private val easing = android.view.animation.PathInterpolator(0.2f, 0f, 0f, 1f)

    private fun slide(from: Float, to: Float, foreground: Boolean): Animation {
        val direction = if (menu.layoutDirection == View.LAYOUT_DIRECTION_RTL) -1 else 1
        val relative = Animation.RELATIVE_TO_PARENT
        return TranslateAnimation(relative, from * direction, relative, to * direction,
            relative, 0f, relative, 0f).apply {
            duration = 220
            interpolator = easing
            zAdjustment = if (foreground) Animation.ZORDER_TOP else Animation.ZORDER_NORMAL
        }
    }

    private fun display(onMenu: Boolean, previous: Int) {
        val next = if (onMenu) 0 else 1
        if (pages.displayedChild == next) return
        val forward = page > previous
        val motion = pages.isLaidOut
        pages.inAnimation = if (!motion) null else slide(if (forward) 1f else -0.25f, 0f, forward)
        pages.outAnimation = if (!motion) null else slide(0f, if (forward) -0.25f else 1f, !forward)
        pages.displayedChild = next
    }

    fun clearReportConsent() {
        support.body.findViewWithTag<CheckBox>("include_transcript")?.isChecked = false
    }

    private fun navigate(target: Int) {
        clearReportConsent()
        activity.currentFocus?.clearFocus()
        imm.hideSoftInputFromWindow(scroll.windowToken, 0)
        if (page == GUIDE && target == MENU) {
            menuFromGuide = step != SetupStep.READY
            practice = false
        }
        val previous = page
        page = target
        if (sections.getOrNull(page) == support) {
            support.body.removeAllViews()
            Support.populate(activity, support.body)
        }
        if (target != MENU) scroll.scrollTo(0, 0)
        refresh(previous)
    }

    fun back(): Boolean {
        when {
            page >= 0 -> navigate(MENU)
            page == MENU && menuFromGuide -> navigate(GUIDE)
            else -> return false
        }
        return true
    }

    fun restorePage(index: Int) {
        if (index in sections.indices || index == MENU) navigate(index)
    }

    private var step: SetupStep? = null
    private var wasReady = false
    private var practice = false
    private val observer = object : ContentObserver(Handler(Looper.getMainLooper())) {
        override fun onChange(selfChange: Boolean) = refresh()
    }

    init {
        keyboard.body.addView(checklist)
        menu.adapter = adapter
        menu.setOnItemClickListener { _, _, position, _ -> navigate(position) }
        support.describe("진단 기록 확인 및 이메일 작성")
        listOf(progress, title, detail, action, test).forEach { root.addView(it) }
        sections.forEach { root.addView(it.body) }
        root.addView(allSettings)
        action.setOnClickListener {
            when (step) {
                SetupStep.MICROPHONE -> microphone()
                SetupStep.ENABLE -> keyboards()
                SetupStep.SELECT -> choose()
                else -> Unit
            }
        }
    }

    private val updateReturn = { refreshReturnButton() }
    fun start() {
        ReturnService.observe(updateReturn)
        activity.contentResolver.registerContentObserver(
            Settings.Secure.getUriFor(Settings.Secure.DEFAULT_INPUT_METHOD), false, observer)
    }

    fun stop() {
        ReturnService.removeObserver(updateReturn)
        activity.contentResolver.unregisterContentObserver(observer)
    }

    fun open(intent: Intent) {
        try {
            activity.startActivity(intent)
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(activity, "기기에서 이 화면을 열 수 없습니다.", Toast.LENGTH_LONG).show()
        }
    }

    fun issueKey(provider: Provider) {
        val url = when (provider) {
            Provider.Groq -> "https://console.groq.com/keys"
            Provider.OpenAI -> "https://platform.openai.com/api-keys"
            Provider.ElevenLabs -> "https://elevenlabs.io/app/developers/api-keys"
        }
        open(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
    }

    private fun granted() = activity.checkSelfPermission(Manifest.permission.RECORD_AUDIO) ==
        PackageManager.PERMISSION_GRANTED

    private fun blocked() = prefs.data.getBoolean("mic_denied", false) &&
        !activity.shouldShowRequestPermissionRationale(Manifest.permission.RECORD_AUDIO)

    fun microphone() {
        if (granted() || blocked()) {
            open(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:${activity.packageName}")))
        } else activity.requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), 1)
    }

    fun permissionResult(granted: Boolean) {
        prefs.data.edit().putBoolean("mic_denied", !granted).apply()
        refresh()
    }

    private fun enabled() = imm.enabledInputMethodList.any { it.component == ime }
    fun keyboards() = open(Intent(Settings.ACTION_INPUT_METHOD_SETTINGS))
    fun choose() {
        if (enabled()) imm.showInputMethodPicker() else keyboards()
    }

    fun saved(secret: EditText) {
        secret.clearFocus()
        imm.hideSoftInputFromWindow(secret.windowToken, 0)
        refresh()
    }

    private fun show(heading: String, hint: String, button: String = "") {
        title.text = heading
        detail.text = hint
        action.text = button
        action.visibility = if (button.isEmpty()) View.GONE else View.VISIBLE
    }

    fun refresh(previous: Int = page) {
        val selected = Settings.Secure.getString(activity.contentResolver, Settings.Secure.DEFAULT_INPUT_METHOD)
        val selectedHere = selected?.let(ComponentName::unflattenFromString) == ime
        val permissions = listOf(prefs.data.contains(prefs.provider.name), granted(), enabled(), selectedHere)
        val current = SetupStep.next(permissions[1], permissions[2], permissions[0], selectedHere)
        checks.forEachIndexed { i, row ->
            val state = when {
                permissions[i] -> "✓ 완료"
                current.ordinal == i -> "지금 설정"
                else -> "대기"
            }
            row.text = listOf("${i + 1}. ${steps[i]}", state).joinToString("    ")
            row.setTextColor(if (permissions[i]) teal else if (current.ordinal == i) amber else muted)
        }
        val count = permissions.count { it }
        keyboard.describe(if (count == 4) "✓ 필수 설정 4개 완료" else "필수 설정 $count / 4  ·  ${steps[current.ordinal]} 필요",
            if (count == 4) teal else amber)
        val ready = current == SetupStep.READY
        val restoring = wasReady && step == SetupStep.SELECT && ready
        if (ready && !wasReady) {
            practice = step != null
            wasReady = true
        }
        // Switching to a typing keyboard for a password or a correction keeps the editor visible.
        val returning = wasReady && current == SetupStep.SELECT
        val configured = ready || returning
        if (step != current) {
            if (!returning && !restoring) scroll.scrollTo(0, 0)
            step = current
        }
        progress.text = when {
            configured -> "필수 설정 완료"
            count == 0 -> "필수 설정 · 1 / 4"
            else -> "필수 설정 $count / 4 완료  ·  지금 할 일"
        }
        when (current) {
            SetupStep.MICROPHONE -> if (blocked()) show("마이크 권한 다시 켜기",
                "앱 정보에서 ‘권한’ → ‘마이크’ → ‘앱 사용 중에만 허용’을 선택하고 돌아오세요.", "앱 정보 열기")
            else show("마이크 사용 허용",
                "녹음 버튼을 누를 때만 마이크를 사용합니다. 다음 화면에서 ‘앱 사용 중에만 허용’을 선택하세요.", "마이크 허용하기")
            SetupStep.ENABLE -> show("키보드 목록에 추가",
                "기존 키보드는 켜 두고 Givoice 스위치를 켜세요. 키보드가 입력 내용을 볼 수 있다는 안내를 읽고 동의하면 확인을 누르세요. 추가 안내가 뜨면 확인한 뒤 뒤로 가기로 돌아오세요.", "키보드 목록 열기")
            SetupStep.SERVICE -> show("어떤 음성 인식 서비스를 쓸까요?",
                "API 키는 서비스의 개인 인증 코드예요. 이미 키가 있다면 서비스를 고르고 바로 붙여 넣으세요.")
            SetupStep.SELECT -> if (returning) show("일반 키보드 사용 중",
                "음성 입력을 다시 쓰려면 목록에서 Givoice를 선택하세요.", "Givoice로 돌아가기")
            else show("기본 키보드 선택",
                "목록에서 Givoice를 누르세요. 일반 키보드가 필요할 때는 녹음 전에 ⌨ 버튼을 누르세요.", "Givoice 선택하기")
            SetupStep.READY -> show("음성 입력 해보기",
                "아래 칸을 누른 뒤 ‘녹음’을 누르세요. 말한 뒤 빨간 버튼을 다시 누르면 여기에 글자가 나타납니다.\n${prefs.provider.name} · API 키 저장됨")
        }
        if (ready) {
            menuFromGuide = false
            if (page == GUIDE && !practice) page = MENU
        }
        val inGuide = page == GUIDE
        val currentSection = sections.getOrNull(page)
        val onMenu = page == MENU
        activity.showTitle(currentSection?.name ?: "Givoice 설정", page >= 0 || (onMenu && menuFromGuide))
        if (onMenu) {
            display(true, previous)
            return
        }
        for (v in listOf(progress, title, detail, action, test, allSettings)) {
            v.visibility = when {
                !inGuide -> View.GONE
                v == action && action.text.isEmpty() -> View.GONE
                v == test && (!configured || !practice) -> View.GONE
                else -> View.VISIBLE
            }
        }
        sections.forEach { section ->
            val show = section == currentSection || (inGuide && section == service && current == SetupStep.SERVICE)
            section.body.visibility = if (show) View.VISIBLE else View.GONE
        }
        refreshReturnButton()
        display(false, previous)
    }

    private fun refreshReturnButton() {
        val services = Settings.Secure.getString(activity.contentResolver, Settings.Secure.ENABLED_ACCESSIBILITY_SERVICES)
        val allowed = services.orEmpty().split(':').any {
            ComponentName.unflattenFromString(it) == ComponentName(activity, ReturnService::class.java)
        }
        returnButton.text = when {
            ReturnService.connected() -> "복귀 마이크  ·  연결됨   ›"
            allowed -> "복귀 마이크  ·  연결 확인   ›"
            else -> "복귀 마이크  ·  설정 안 함   ›"
        }
    }
}
