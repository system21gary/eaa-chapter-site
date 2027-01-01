/**
 * What is new on the website, in members' words.
 *
 * The monthly newsletter's "New on the website" section is drawn from this
 * list; with nothing new, the section is left out. So: when a change is
 * something a member would notice, add an entry in the same change. Leave out
 * fixes, board or admin tools, and anything that only matters to whoever runs
 * the site.
 *
 *   id     never changes and is never reused (it is how the newsletter knows
 *          an entry has already been sent)
 *   date   the day the change was made, chapter time
 *   title  a few words
 *   text   one or two plain sentences: what a member can now do
 *   path   optional page on the site to link to
 */
export const SITE_UPDATES = [
  {
    id: 'fly-outs-calendar',
    date: '2026-12-17',
    title: 'Fly-outs calendar',
    text: 'Fly-ins within reach of 4B0, plus trips members post. Press "I\'d go", chat about the trip, and check the weather for the field.',
    path: '/members/flyins',
  },
  {
    id: 'builds-hide-registration',
    date: '2026-12-21',
    title: 'More private build pages',
    text: 'Your aircraft\'s registration is now shown only to signed-in members, not to the public.',
    path: '/members/builds',
  },
  {
    id: 'eaa1699-org',
    date: '2026-12-22',
    title: 'Our own address',
    text: 'The chapter website now lives at eaa1699.org.',
    path: '/',
  },
  {
    id: 'monthly-newsletter',
    date: '2027-01-01',
    title: 'This newsletter',
    text: 'A monthly round-up by email. You can switch it on or off on your account page.',
    path: '/members/account',
  },
];
