# Android 첫 Google Play 출시 계획

**다음 검토일은 2027년 1월 10일**이다. [이슈 #8](https://github.com/zidell/givoice/issues/8)에 실사용 결과와 출시 여부를 기록한다. 자동 공개 일정은 없다.

2026년 12월 27일 병합한 `55fd5ca`가 갤럭시 실사용 기준이다. [Android 사용법과 테스트](../native/android/README.md), [한국어 등록 문구와 촬영안](android-play-listing.ko.md)을 함께 본다. 기존 GitHub Actions는 데스크톱만 빌드한다.

## 1. 실사용 기간에 확인할 일

- [ ] Play Console에서 프로덕션 액세스 상태를 먼저 확인한다. 2023년 11월 13일 이후 만든 개인 계정에 [비공개 테스트 요건](https://support.google.com/googleplay/android-developer/answer/14151465?hl=ko)이 적용되면 최소 12명이 14일 연속 참여한 뒤 프로덕션 액세스를 신청한다. 갤럭시 한 대에서 직접 설치한 기간은 이 요건에 포함되지 않는다.
- [ ] 1~2주간 기능 추가를 보류한다. 일반 키보드 복귀, 비밀번호 칸 전환, 화면 꺼짐 후 마이크 해제, 장시간 대기 후 메모리와 배터리, 자동 엔터 중복·오전송을 확인한다. 재현 절차에 실제 키나 대화 내용을 넣지 않는다.
- [ ] 키가 없는 사람에게 먼저 스토어 초안을 보여 준다. 설치 전에 **어느 서비스에 가입해야 하는지, 본인 API 키가 왜 필요한지, 비용이 생길 수 있는지** 설명할 수 있는지 확인한다.

## 2. 배포용 빌드 준비

- [ ] [빌드 설정](../native/android/build.gradle)의 앱 ID `io.github.zidell.givoice`를 확정한다. 현재 버전은 `0.1`, versionCode는 1이다. 제출 당일 [대상 API 요건](https://developer.android.com/google/play/requirements/target-sdk?hl=ko)과 [16KB 페이지 호환성](https://developer.android.com/guide/practices/page-sizes?hl=ko)을 실제 AAB와 네이티브 라이브러리에서 확인한다.
- [ ] Android 변경과 공유 오디오·효과음 변경 시 단위 테스트, 린트, 빌드를 자동 실행하도록 CI를 추가한다. [Play 앱 서명](https://developer.android.com/studio/publish/app-signing?hl=ko)과 업로드 키를 준비한다. 서명 자료는 저장소 밖에서 관리하고 공개 단계는 수동 승인으로 분리한다.
- [ ] `native/android`에서 서명 설정 후 `./gradlew testDebugUnitTest lintDebug bundleRelease`를 실행한다. 서명과 버전을 확인하고 내부 테스트 트랙으로 설치한다. 개발용 고정 문장 옵션과 테스트 편집기가 없는지 확인한다.
- [ ] 별도 기기에서 신규 설치와 Play 서명본 간 업데이트를 확인한다. 현재 갤럭시의 디버그 앱과 배포본의 서명이 다르면 덮어쓸 수 없다. 키 재발급·재입력 방법과 단어 설정 보존을 확인하기 전에는 실사용 앱을 지우지 않는다.

## 3. 스토어 등록과 심사

- [ ] [등록정보](https://support.google.com/googleplay/android-developer/answer/9859152?hl=ko)에 한국어 초안을 옮긴다. 첫 줄과 첫 이미지에서 본인 API 키 필수 조건이 보이는지 휴대폰 미리보기로 확인한다. [Groq 한도](https://console.groq.com/docs/rate-limits)와 [키 발급 경로](https://console.groq.com/keys)는 제출 시 다시 확인한다.
- [ ] [미리보기 애셋](https://support.google.com/googleplay/android-developer/answer/1078870?hl=ko)에 맞춘 아이콘, 그래픽 이미지, 스크린샷과 지원 이메일을 준비한다. 콘텐츠 등급, 대상 연령, 광고 여부를 실제 배포본 기준으로 작성한다.
- [ ] [개인정보 안내](privacy.md)의 Android 진단 기록 보관·공유 안내를 검토한다. Android의 음성·인식 단어 전송, 모델 조회, 키 암호화, 임시 녹음과 삭제, 접근성 화면 정보의 기기 내 처리, 문의처를 반영해 공개 URL과 앱 내 링크를 마련한다. [사용자 데이터 정책](https://support.google.com/googleplay/android-developer/answer/10144311?hl=ko)과 [데이터 보안 양식](https://support.google.com/googleplay/android-developer/answer/10787469?hl=ko)을 실제 동작과 대조한다.
- [ ] [접근성 서비스 신고](https://support.google.com/googleplay/android-developer/answer/10964491?hl=ko)를 준비한다. 복귀 버튼과 전송 보조가 읽는 정보, 동작 범위, 거부해도 가능한 기능을 앱에서 별도로 고지하고 동의를 확인한다. 허용·거절 과정과 실제 동작을 예시 입력으로 촬영한다.
- [ ] [심사팀 앱 액세스 안내](https://support.google.com/googleplay/android-developer/answer/15748846?hl=en)를 준비한다. 심사자가 개인 API 키를 발급하거나 결제할 필요 없이 실제 음성 입력을 확인할 수 있도록 제공사 약관에 맞는 검토 경로를 검증한다. 인증 정보는 공개 문서·이슈·영상에 넣지 않는다.

## 4. 출시 판단과 이후 수정

- [ ] 내부 테스트에서 가입 후 첫 입력, 기존 키 직접 입력, 잘못된 키와 한도 초과, 마이크 거절 후 복구, 접근성 없이 녹음, 일반 키보드 복귀를 검증한다. 실제 서비스로 인식 결과를 확인한다.
- [ ] 검토일에 미해결 문제와 계정 요건을 이슈에 기록한다. 준비가 끝나면 공개 승인을 받고 진행한다. 보류하면 이유와 다음 검토일을 남긴다.
- [ ] 이후 수정 때마다 versionCode를 올리고 서명한 AAB로 업데이트 설치 및 기존 설정 유지를 확인한다. 출시 노트와 데이터 처리 변경 여부를 검토한 뒤 공개한다.
