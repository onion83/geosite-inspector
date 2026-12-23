#!/usr/bin/env python3
"""Real headless-browser checks. No mocked API results or external data downloads."""
import argparse
import pathlib
import sys
from playwright.sync_api import sync_playwright, expect
from api import Service

p = argparse.ArgumentParser()
p.add_argument('--binary', type=pathlib.Path, required=True)
p.add_argument('--lib', type=pathlib.Path, required=True)
p.add_argument('--file', type=pathlib.Path, required=True)
p.add_argument('--chromium', default='/usr/bin/chromium')
p.add_argument('--output', type=pathlib.Path, required=True)
a = p.parse_args()
a.output.mkdir(parents=True, exist_ok=True)
service = Service(a.binary.resolve(), a.lib.resolve(), a.file.resolve(), a.output.resolve())
try:
    with sync_playwright() as pw:
        browser = pw.chromium.launch(executable_path=a.chromium, headless=True, args=['--no-sandbox', '--disable-dev-shm-usage'])
        page = browser.new_page(viewport={'width': 1440, 'height': 1100}, device_scale_factor=1)
        errors = []
        requests = []
        page.on('pageerror', lambda e: errors.append(str(e)))
        page.on('request', lambda req: requests.append((req.method, req.url)))
        page.goto(service.url)
        expect(page.locator('#service-label')).to_have_text('本地数据库 · 只读')
        expect(page.locator('#stat-groups')).not_to_have_text('—')
        assert page.locator('input[type=file]').count() == 0
        assert page.locator('[data-source]').count() == 0
        expect(page.locator('#group-results .group-item').first).to_be_visible()

        def search(query, mode='all', tag='gfw'):
            page.locator('#mode').select_option(mode)
            page.locator('#query').fill(query)
            page.locator('#tag').fill(tag)
            page.locator('#search-button').click()
            expect(page.locator('#query-summary')).not_to_have_text('查询中…')
            page.wait_for_function("!document.getElementById('query-results').classList.contains('loading-state')")

        search('google.com')
        expect(page.locator('#query-results .hit-group button')).to_have_text('gfw')
        page.screenshot(path=str(a.output / 'desktop.png'), full_page=True)
        page.locator('#query-results .hit-group button').click()
        expect(page.locator('#groups-title')).to_have_text('gfw')
        expect(page.locator('#group-results .rule-row').first).to_be_visible()
        page.locator('#group-back').click()
        page.locator('#group-filter').fill('steam')
        expect(page.locator('#group-results .group-item').filter(has=page.get_by_text('steam', exact=True))).to_have_count(1)
        page.locator('#group-results .group-item').filter(has=page.get_by_text('steam', exact=True)).click()
        expect(page.locator('#group-attributes button').filter(has_text='@cn')).to_be_visible()
        page.locator('#group-attributes button').filter(has_text='@cn').click()
        expect(page.locator('#groups-title')).to_have_text('steam@cn')
        expect(page.locator('#group-results .rule-row').first).to_be_visible()
        search('steamchina.com', tag='steam@cn')
        expect(page.locator('#query-results .hit-group button')).to_have_text('steam')
        page.screenshot(path=str(a.output / 'attributes.png'), full_page=True)

        search('google', mode='keyword')
        expect(page.locator('#query-results .rule-row')).to_have_count(100)
        expect(page.locator('#query-more')).to_be_visible()
        page.locator('#query-more').click()
        expect(page.locator('#query-results .rule-row')).to_have_count(200)
        search('^google[.]com$', mode='regexp')
        expect(page.locator('#query-results .rule-value')).to_have_text('google.com')
        search('[', mode='regexp')
        expect(page.locator('#query-results')).to_contain_text('invalid regexp')
        search('<img src=x onerror=alert(1)>', mode='keyword')
        expect(page.locator('#query-results')).to_contain_text('没有找到匹配结果')
        assert page.locator('#query-results img').count() == 0

        search('google.com')
        page.locator('#group-back').click()
        page.locator('#group-filter').fill('google')
        expect(page.locator('#group-results .group-name').filter(has_text='google').first).to_be_visible()
        page.wait_for_function("Array.from(document.querySelectorAll('#group-results .group-name')).every(e => e.textContent.includes('google'))")
        for width in (390, 320):
            page.set_viewport_size({'width': width, 'height': 844})
            assert page.evaluate('document.documentElement.scrollWidth <= window.innerWidth'), f'overflow at {width}px'
        page.set_viewport_size({'width': 390, 'height': 844})
        page.screenshot(path=str(a.output / 'mobile.png'), full_page=True)
        assert not errors, errors
        assert all(method == 'GET' and url.startswith(service.url + '/') for method, url in requests), requests
        browser.close()
    print('Browser checks passed: real lookup, groups, attributes, keyword pagination, regex errors, 320/390px layouts; read-only same-origin requests')
finally:
    service.close()
